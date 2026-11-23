#include "promzona/world.hpp"
#include <deque>
#include <limits>
#include <cstddef>

namespace Promzona
{
namespace
{
constexpr double noHit = std::numeric_limits<double>::infinity();
constexpr std::array<double, 6> wantedCost{1, 1.6, 2.5, 3.8, 5.5, 7.5};
bool slab(double origin, double direction, double extent, double &near, double &far)
{
    if (std::abs(direction) < 1e-10)
        return std::abs(origin) <= extent;
    double lo = (-extent - origin) / direction, hi = (extent - origin) / direction;
    if (lo > hi)
        std::swap(lo, hi);
    near = std::max(near, lo);
    far = std::min(far, hi);
    return near <= far;
}
// Which of the city's colliders a ray can reach. The ray tests turn the ray into the frame of
// every box they are given, and of the tens of thousands of boxes nearly all lie nowhere near
// it. A box is passed over when its centre is further from the tested stretch of the ray than
// its two half extents together, which is never less than its half diagonal, and a centimetre
// more, far above the rounding of the tests. Such a box cannot be hit: the answers stay the same.
class RayReach
{
    Vec2 origin_, direction_;
    double squared_, scale_;

  public:
    RayReach(Vec2 origin, Vec2 direction)
        : origin_(origin), direction_(direction), squared_(direction.length2()), scale_(std::sqrt(squared_))
    {
    }
    // `limit` is counted in lengths of the direction, as the ray tests count it. Written so
    // that a value that is not a number never passes a box over.
    bool misses(const Body &b, double limit) const
    {
        const double reach = std::abs(b.halfW) + std::abs(b.halfH) + .01;
        const Vec2 rel = b.p - origin_;
        const double along = dot(rel, direction_);
        return along < -reach * scale_ || along > limit * squared_ + reach * scale_ ||
               rel.length2() * squared_ - along * along > reach * reach * squared_;
    }
};

double rocket_muzzle(const World &world)
{
    return world.controlledCar >= 0 ? world.cars[world.controlledCar].body.halfH + .3 : .8;
}

double sight_reach(const World &world, const Weapon &weapon, Vec2 start, Vec2 dir, double y, double slope)
{
    const int owner = world.controlledCar;
    if (weapon.id != WeaponId::bazooka)
        return world.traceAttack(start, dir, y, slope, weapon.range, owner).distance;

    // The launch checks the space ahead of the muzzle before the rocket starts its own travel.
    const double muzzle = rocket_muzzle(world);
    const auto launch = world.traceAttack(start, dir, y, slope, muzzle, owner);
    if (launch.kind != HitKind::none)
        return launch.distance;
    return muzzle + world.traceAttack(start + dir * muzzle, dir, y + slope * muzzle, slope,
                                     weapon.range, owner).distance;
}
} // namespace

// Port of CityTraffic's slab ray tests; test all three axes, including entering a roof.
double ray_prism(Vec2 origin, Vec2 direction, double y, double slope, const Body &b, double limit)
{
    auto o = rotate(origin - b.p, -b.angle), d = rotate(direction, -b.angle);
    double near = 0, far = limit;
    return slab(o.x, d.x, b.halfW, near, far) && slab(o.z, d.z, b.halfH, near, far) &&
                   slab(y - b.height, slope, b.verticalExtent * .5, near, far) && far >= 0
               ? near
               : noHit;
}
double ray_person(Vec2 origin, Vec2 direction, double y, double slope, const Body &b, double limit)
{
    auto delta = b.p - origin;
    double along = dot(delta, direction), side = delta.length2() - along * along;
    if (side > b.radius * b.radius)
        return noHit;
    double half = std::sqrt(std::max(0., b.radius * b.radius - side));
    double near = std::max(0., along - half), far = std::min(limit, along + half);
    if (near > far || !slab(y - b.height, slope, b.verticalExtent * .5, near, far))
        return noHit;
    return near;
}
double wanted_points(double level)
{
    if (!std::isfinite(level))
        return 0;
    double points = 0;
    for (int i = 0; i < 6; i++)
        points += clamp(level - i, 0., 1.) * wantedCost[i];
    return points;
}
double wanted_from_points(double points)
{
    if (!std::isfinite(points))
        return 0;
    points = std::max(0., points);
    for (int i = 0; i < 6; i++)
    {
        if (points <= wantedCost[i])
            return i + points / wantedCost[i];
        points -= wantedCost[i];
    }
    return 6;
}
std::span<const int> police_roster(int level)
{
    static constexpr std::array<int, 9> one{3, 6}, two{3, 6, 3}, three{3, 6, 3, 7, 7},
        four{3, 6, 7, 7, 13, 13}, five{3, 6, 7, 7, 13, 13, 14, 14}, six{3, 6, 7, 7, 13, 13, 14, 14, 12};
    switch (level)
    {
    case 1:
        return {one.data(), 2};
    case 2:
        return {two.data(), 3};
    case 3:
        return {three.data(), 5};
    case 4:
        return {four.data(), 6};
    case 5:
        return {five.data(), 8};
    case 6:
        return six;
    default:
        return {};
    }
}

AttackHit World::traceAttack(Vec2 from, Vec2 dir, double y, double slope, double range, int ignoreCar,
                             bool includePlayer, const Person *shooter) const
{
    AttackHit hit{HitKind::none, -1, range};
    // The visible water is a horizontal plane clipped by the bed. A nearer deck,
    // bank, vehicle or person still wins the same closest-hit test.
    if (slope < 0 && y >= CityLayout::waterLevel)
    {
        double at = (CityLayout::waterLevel - y) / slope;
        if (at <= range)
        {
            Vec2 point = from + dir * at;
            if (terrain.bed_height(point.x, point.z) < CityLayout::waterLevel)
                hit = {HitKind::water, -1, at};
        }
    }
    for (double at = .25; at <= hit.distance; at += .25)
        if (scenerySolid(from + dir * at, y + slope * at, .03))
        {
            hit = {HitKind::scenery, -1, at};
            break;
        }
    const RayReach reach(from, dir);
    for (auto &b : staticBodies)
    {
        if (reach.misses(b, hit.distance))
            continue;
        double at = ray_prism(from, dir, y, slope, b, hit.distance);
        if (at < hit.distance)
            hit = {HitKind::scenery, -1, at};
    }
    for (size_t i = 0; i < cars.size(); i++)
    {
        if (int(i) == ignoreCar || cars[i].falling || reach.misses(cars[i].body, hit.distance))
            continue;
        double at = ray_prism(from, dir, y, slope, cars[i].body, hit.distance);
        if (at < hit.distance)
            hit = {HitKind::car, int(i), at};
    }
    for (size_t i = 0; i < people.size(); i++)
    {
        if (&people[i] == shooter || people[i].dead || people[i].riding >= 0)
            continue;
        double at = ray_person(from, dir, y, slope, people[i].body, hit.distance);
        if (at < hit.distance)
            hit = {HitKind::person, int(i), at};
    }
    if (includePlayer && controlledCar < 0 && health > 0)
    {
        double at = ray_person(from, dir, y, slope, player, hit.distance);
        if (at < hit.distance)
            hit = {HitKind::player, -1, at};
    }
    return hit;
}
bool World::blastVisible(Vec2 from, double y, Vec2 to, double targetY) const
{
    auto delta = to - from;
    double distance = delta.length();
    if (distance < .01)
        return true;
    auto dir = delta / distance;
    double slope = (targetY - y) / distance;
    const RayReach reach(from, dir);
    for (auto &b : staticBodies)
        if (!reach.misses(b, distance) && ray_prism(from, dir, y, slope, b, distance) < distance - .01)
            return false;
    for (double at = .4; at < distance; at += .4)
        if (scenerySolid(from + dir * at, y + slope * at, .02))
            return false;
    return true;
}
void World::addCrime(double severity)
{
    if (!std::isfinite(severity) || severity <= 0 || health <= 0)
        return;
    if (job.passenger() && job.acquired && job.ride.car == controlledCar && job.ride.scares < 3 &&
        time - job.ride.crime_at > .01)
    {
        ++job.ride.scares;
        job.ride.crime_at = time;
        notify(L"Пассажир испуган. Оплата снижена");
    }
    wanted = wanted_from_points(wanted_points(wanted) + severity);
    wantedCooldown = 12;
    lastCrimeAt = time;
}
void World::reportCrime(double severity, double radius, bool sight)
{
    auto from = position();
    double y = controlledCar >= 0 ? cars[controlledCar].body.height : player.height;
    for (auto &p : people)
        if (!p.dead && (p.body.p - from).length2() < radius * radius &&
            (!sight || blastVisible(from, y, p.body.p, p.body.height)))
        {
            addCrime(severity);
            return;
        }
    for (auto &c : cars)
        if ((c.model == 3 || c.responding) && !c.destroyed &&
            &c != (controlledCar >= 0 ? &cars[controlledCar] : nullptr) &&
            (c.body.p - from).length2() < 70 * 70 &&
            (!sight || blastVisible(from, y, c.body.p, c.body.height)))
        {
            addCrime(severity);
            return;
        }
}
void World::killPerson(Person &p, Vec2 velocity, bool playerCaused, bool drowned)
{
    if (p.dead)
        return;
    if (p.ownedScooter >= 0 && scooters[p.ownedScooter].rider >= 0)
        releaseScooter(p.ownedScooter, velocity);
    p.riding = -1;
    p.waitingLine = p.waitingStop = -1;
    p.dead = true;
    p.diedAt = time;
    p.drowned = drowned;
    if (!drowned)
        addMark({p.body.p, p.body.p, time, 85., p.body.roadLevel, MarkKind::blood});
    p.rescueAfter = time + 7.;
    p.knockedUntil = p.injuredUntil = 0;
    p.health = 0;
    p.aimSeconds = p.alertUntil = 0;
    p.burstLeft = 0;
    p.burnUntil = 0;
    p.body.v = velocity;
    p.body.wake();
    if (job.kind == JobKind::elimination && &p == &people[job.actor])
        finishJob(playerCaused, L"Заказ сорван");
    else if (job.passenger() && &p == &people[job.actor])
        finishJob(false);
    if (!drowned)
        alarmWitnesses(p.body.p, p.body.height, playerCaused);
    if (p.sidearm != WeaponId::none && pickups.size() < 5000)
        pickups.push_back({p.body.p, p.sidearm, false, 1., false, true, p.body.roadLevel});
    p.sidearm = WeaponId::none;
    if (std::ranges::count_if(pickups, [](const Pickup &drop)
                              { return !drop.health && !drop.energy && drop.weapon == WeaponId::none; }) <
        240)
        pickups.push_back({p.body.p, WeaponId::none, false, 1., false, true, p.body.roadLevel});
    if (!drowned)
        sounds.push_back({"impact", p.body.p, .8});
}
void World::damageCar(Car &c, double amount, bool playerCaused)
{
    if (c.destroyed || c.falling || !std::isfinite(amount) || amount <= 0)
        return;
    if (godMode && controlledCar >= 0 && !transitPassenger() && &c == &cars[controlledCar])
        return;
    amount *= c.kind == 11 ? .11 : .5; // Original durability budget and tank armour.
    c.health = std::max(-.5, c.health - amount);
    c.lastDamageAt = time;
    c.safeDrivingTime = 0;
    if (playerCaused && (c.fireTime > 0 || c.health <= .32))
        c.firePlayerCaused = true;
    if (c.fireTime > 0)
        c.fireTime += amount * 12;
    else if (c.health <= .32)
    {
        c.fireTime = .001;
        sounds.push_back({"fire", c.body.p, .6});
    }
}
// CityTraffic.AfterContacts measures the solver's change in velocity, rather than
// speed alone: a fast car travelling without contact must not take damage.
void World::vehicleImpact(Car &c, double hit, Vec2 change)
{
    if (c.recovering)
        return;
    if (hit > 1.5 && std::isfinite(hit))
        c.apply_impact_rotation(change);
    if (!std::isfinite(hit) || hit <= 1.5 || c.impactCooldown > 0)
        return;
    c.impactCooldown = .4;
    if (c.destroyed)
    {
        // Port of WreckAfterContacts: a wreck that is struck clangs, hops and sheds scrap.
        c.verticalVelocity = std::max(c.verticalVelocity, std::min(1.5, std::max(0., hit - 6) * .10));
        sounds.push_back({"impact", c.body.p, std::min(.8, hit / 12)});
        emit(c.body.p, c.lift + .5, c.body.roadLevel, ParticleKind::debris, 6, 2);
        return;
    }
    sounds.push_back({"impact", c.body.p, std::min(1., hit / 10)});
    if (controlledCar >= 0 && !transitPassenger() && &c == &cars[controlledCar] && hit > 2.5)
        reportCrime(std::min(.3, hit * .018));
    const double before = c.health;
    damageCar(c, hit * .025);
    // One burst of fire when a hard blow all but finishes the car, not at every bump.
    if (before > .05 && c.health <= .05 && hit > 6)
    {
        emit(c.body.p, 1.1, c.body.roadLevel, ParticleKind::fire, 36, 5);
        emit(c.body.p, 1, c.body.roadLevel, ParticleKind::smoke, 24, 2);
        emit(c.body.p, .8, c.body.roadLevel, ParticleKind::debris, 24, 6);
    }
    c.verticalVelocity = std::max(c.verticalVelocity, hit > 6 ? std::min(2.8, (hit - 6) * .14) : 0.);
    emit(c.body.p, .65, c.body.roadLevel, ParticleKind::spark, 18, 4);
    emit(c.body.p, .6, c.body.roadLevel, ParticleKind::debris, 8, 3);
    addScuffs(c);
    if (c.health <= 0)
        destroyCar(c);
}
void World::destroyCar(Car &c)
{
    if (c.destroyed)
        return;
    c.destroy(); // Finite mass and continuing gravity/contact integration.
    c.fireTime = 0;
    explode(c.body.p, c.body.height, 1, true, c.firePlayerCaused);
}
void World::explode(Vec2 p, double y, double strength, bool vehicleBlast, bool playerCaused)
{
    struct Blast
    {
        Vec2 p;
        double y, strength;
        bool vehicle;
    };
    std::deque<Blast> pending{{p, y, strength, vehicleBlast}};
    // No recursive chain reactions. A car is marked destroyed before queuing its blast.
    while (!pending.empty())
    {
        auto b = pending.front();
        pending.pop_front();
        scare_wildlife(b.p, b.y, 5. * b.strength);
        sounds.push_back({"explosion", b.p, b.vehicle ? 1. : .95});
        if (playerCaused)
            reportCrime(.45, 80, false);
        // Fire, smoke and scrap, as CityTraffic.Explode and RocketBlast throw them. The
        // middle of a car is 0.8 m above its wheels.
        {
            const double floor = floorBelow(b.p, b.y);
            const Vec3 at{float(b.p.x), float(b.y + (b.vehicle ? .2 : 0)), float(b.p.z)};
            emit(at, floor, ParticleKind::fire, b.vehicle ? 55 : 45, b.vehicle ? 7 : 6);
            emit(at + Vec3{0, b.vehicle ? .5f : 0, 0}, floor, ParticleKind::smoke, b.vehicle ? 32 : 26, 3);
            emit(at, floor, ParticleKind::debris, b.vehicle ? 40 : 24, b.vehicle ? 8 : 7);
        }
        auto effect = [&](Vec2 target, double targetY, double radius)
        {
            double distance = std::hypot((target - b.p).length(), targetY - b.y);
            return distance < radius && blastVisible(b.p, b.y, target, targetY)
                       ? (1 - distance / radius) * b.strength
                       : 0.;
        };
        for (auto &c : cars)
        {
            if (c.falling)
                continue;
            double s = effect(c.body.p, c.body.height, b.vehicle ? 10 : 8);
            if (s <= 0)
                continue;
            auto d = c.body.p - b.p;
            c.body.impulse(d / std::max(.5, d.length()) * (s * (b.vehicle ? 6250 : 5000)));
            c.verticalVelocity += s * (b.vehicle ? 1.4 : 2);
            c.wreckSupported = false;
            damageCar(c, (b.vehicle ? 2.1 : 3.2) * s, playerCaused);
            if (c.health <= 0 && !c.destroyed)
            {
                c.destroy();
                c.fireTime = 0;
                pending.push_back({c.body.p, c.body.height, 1, true});
            }
        }
        for (auto &person : people)
        {
            if (person.dead)
                continue;
            double s = effect(person.body.p, person.body.height, b.vehicle ? 7.5 : 8);
            if (s <= 0)
                continue;
            person.fear = 2;
            if (playerCaused && person.sidearm != WeaponId::none)
                person.alertUntil = time + 8.;
            person.health -= b.vehicle ? 1 : s * 2;
            auto d = person.body.p - b.p;
            auto v = d / std::max(.5, d.length()) * (6 * s);
            person.body.v += v;
            if (person.health <= 0)
                killPerson(person, v, playerCaused);
        }
        if (controlledCar < 0)
            wound_player(6 * effect(player.p, player.height, 8));
    }
}
// Port of the managed AimHit for the carrier's gun, here for the tank as well: the line is the
// one shoot() fires along, so the mark stands where the shot goes.
std::optional<Vec3> World::gun_sight(double heading) const
{
    if (health <= 0 || controlledCar < 0 || transitPassenger())
        return {};
    const Car &c = cars[controlledCar];
    if (!c.mounted_gun() || c.destroyed)
        return {};
    const auto *w = weapon(c.kind == 11 ? WeaponId::bazooka : WeaponId::automatic);
    const Vec2 start = position(), dir = forward(heading);
    const double y = c.body.height + 1.45, slope = std::tan(clamp(c.turretPitch, -1.2, 1.2));
    const double reach = sight_reach(*this, *w, start, dir, y, slope);
    const Vec2 at = start + dir * reach;
    return Vec3{float(at.x), float(y + slope * reach), float(at.z)};
}
// The managed AimHit for the player on foot. The camera stands over the shoulder, to the side of
// the line of fire and above it, so the middle of the screen is on that line at one distance
// only: nearer than that a shot went to the left of a dot drawn there and below it. The sight is
// drawn on this point instead, which is where the shot lands.
std::optional<Vec3> World::hand_sight(double heading, double pitch) const
{
    if (health <= 0 || controlledCar >= 0 || transitPassenger())
        return {};
    const Weapon *w = inventory.active();
    if (!w)
        return {};
    // The ray shoot() sends; the jet of the flamethrower is level wherever the player looks.
    const Vec2 start = position(), dir = forward(heading);
    const double y = player.height + .47,
                 slope = w->id == WeaponId::flamethrower ? 0. : std::tan(clamp(pitch, -1.2, 1.2));
    const double reach = sight_reach(*this, *w, start, dir, y, slope);
    const Vec2 at = start + dir * reach;
    return Vec3{float(at.x), float(y + slope * reach), float(at.z)};
}
void World::shoot(double heading, double pitch)
{
    if (shotCooldown > 0 || health <= 0)
        return;
    if (transitPassenger() || (controlledCar >= 0 && cars[controlledCar].destroyed))
        return;
    bool mounted = controlledCar >= 0 && cars[controlledCar].mounted_gun();
    bool cannon = mounted && cars[controlledCar].kind == 11;
    auto w = mounted ? weapon(cannon ? WeaponId::bazooka : WeaponId::automatic) : inventory.active();
    if (!w && controlledCar >= 0)
        return;
    if (!mounted && w && !inventory.consume(w->id))
        return;
    shotCooldown = cannon ? 1.65 : w ? w->interval : .6;
    firing = true;
    auto start = position(), dir = forward(heading);
    double y =
        controlledCar >= 0 ? cars[controlledCar].body.height + (mounted ? 1.45 : .3) : player.height + .47;
    if (w)
        scare_wildlife(start, y, 0);
    double slope = std::tan(clamp(pitch, -1.2, 1.2));
    reportCrime(w ? .055 : .015, w ? 60 : 5, false);
    if (w && w->id == WeaponId::flamethrower)
    {
        flame(dir, y);
        return;
    }
    sounds.push_back({w ? std::string(w->sound) : "punch", start, .75});
    if (w && w->id == WeaponId::bazooka)
    {
        const double muzzle = rocket_muzzle(*this);
        auto hit = traceAttack(start, dir, y, slope, muzzle, controlledCar);
        if (hit.kind != HitKind::none)
        {
            if (hit.kind == HitKind::water)
                splash(start + dir * hit.distance, 2.);
            explode(start + dir * std::max(0., hit.distance - .18), y + hit.distance * slope, 1, false, true);
        }
        else
        {
            if (rockets.size() >= 16)
                rockets.erase(rockets.begin());
            rockets.push_back({start + dir * muzzle, dir, y + muzzle * slope, slope, 0, controlledCar});
        }
        return;
    }
    auto hit = traceAttack(start, dir, y, slope, w ? w->range : 1.55, controlledCar);
    if (w && hit.kind == HitKind::water)
        splash(start + dir * hit.distance, mounted ? .75 : .35);
    else if (w)
        bulletSparks(start, dir, y, slope, hit);
    // A fist that lands on metal or a wall is heard.
    else if (hit.kind == HitKind::car || hit.kind == HitKind::scenery)
        sounds.push_back({"impact", start + dir * hit.distance, .35});
    for (int i = 1; w && i < std::min(80, int(hit.distance * 2)); i++)
        particles.push_back(
            {{float(start.x + dir.x * i * .5), float(y + slope * i * .5), float(start.z + dir.z * i * .5)},
             {},
             {1, .7f, .22f},
             .08f,
             .04f});
    if (hit.kind == HitKind::car)
    {
        auto &c = cars[hit.index];
        damageCar(c, w ? w->car_damage : 0, true);
        if (c.health <= 0)
            destroyCar(c);
    }
    if (hit.kind == HitKind::person)
    {
        auto &p = people[hit.index];
        p.health -= w ? w->person_damage : .26;
        if (p.sidearm != WeaponId::none)
            p.alertUntil = time + 8;
        p.fear = 2;
        if (p.health <= 0)
            killPerson(p, dir * 4, true);
        else
        {
            p.body.impulse(dir * 90);
            sounds.push_back({"impact", p.body.p, .4});
        }
    }
}
// Port of the sparks of CityTraffic.Fire: three where a bullet stops short of its range.
void World::bulletSparks(Vec2 from, Vec2 dir, double y, double slope, const AttackHit &hit)
{
    if (hit.kind == HitKind::none || hit.kind == HitKind::water)
        return;
    const Vec2 end = from + dir * hit.distance;
    const double height = y + slope * hit.distance;
    emit(Vec3{float(end.x), float(height), float(end.z)}, floorBelow(end, height), ParticleKind::spark, 3,
         1.5);
}
void World::flame(Vec2 direction, double y)
{
    const double heading = std::atan2(direction.x, direction.z),
                 range = weapon(WeaponId::flamethrower)->range;
    std::vector<bool> heated(cars.size());
    for (int ray = -2; ray <= 2; ray++)
    {
        auto dir = forward(heading + ray * .075);
        auto hit = traceAttack(position(), dir, y, 0, range, controlledCar);
        // Short moving tongues with a random phase, not rows at the cadence of the weapon.
        for (int n = 0; n < 6 && particles.size() < maxParticles; n++)
        {
            const double start = .9 + effectNoise() * 2.1;
            if (hit.distance <= start)
                continue;
            const Vec2 at = position() + dir * start + Vec2{dir.z, -dir.x} * ((effectNoise() - .5) * .12);
            Particle tongue;
            tongue.kind = ParticleKind::flame;
            tongue.p = {float(at.x), float(y + (effectNoise() - .5) * .12), float(at.z)};
            tongue.v = {float(dir.x * 18), float(.3 + effectNoise() * .5), float(dir.z * 18)};
            tongue.span = tongue.life = float(std::min(.38, (hit.distance - start) / 18));
            tongue.size = float(.065 + effectNoise() * .055);
            particles.push_back(tongue);
        }
        if (hit.kind == HitKind::car && !heated[hit.index])
        {
            heated[hit.index] = true;
            auto &c = cars[hit.index];
            if (!c.destroyed)
            {
                damageCar(c, .015, true);
                c.firePlayerCaused = true;
                c.fireTime = std::max(.001, c.fireTime);
            }
        }
        if (hit.kind == HitKind::person)
        {
            auto &p = people[hit.index];
            p.burnUntil = std::max(p.burnUntil, time + 9);
            p.burnPlayerCaused = true;
            p.fear = 2;
        }
    }
    // The player's disc and vehicle are excluded above. Indirect vehicle fire can still burn them.
    if (time >= nextFlameSound)
    {
        sounds.push_back({"fire", position(), .35});
        nextFlameSound = time + .65;
    }
}
void World::combatStep(double dt)
{
    for (size_t i = rockets.size(); i-- > 0;)
    {
        auto &r = rockets[i];
        double remaining = std::min(dt, .25) * 44 / std::sqrt(1 + r.slope * r.slope);
        bool impact = false;
        while (remaining > 1e-8 && r.travel < weapon(WeaponId::bazooka)->range)
        {
            double step = std::min({.5, remaining, weapon(WeaponId::bazooka)->range - r.travel});
            auto hit =
                traceAttack(r.p, r.direction, r.height, r.slope, step + .001, r.travel < 5 ? r.owner_car : -1);
            if (hit.kind != HitKind::none && hit.distance <= step)
            {
                if (hit.kind == HitKind::water)
                    splash(r.p + r.direction * hit.distance, 2.);
                r.p += r.direction * (hit.distance - .18);
                r.height += r.slope * hit.distance;
                impact = true;
                break;
            }
            r.p += r.direction * step;
            r.height += r.slope * step;
            r.travel += step;
            remaining -= step;
        }
        if (impact)
        {
            auto p = r.p;
            double y = r.height;
            rockets.erase(rockets.begin() + static_cast<std::ptrdiff_t>(i));
            explode(p, y, 1, false, true);
        }
        else if (r.travel >= weapon(WeaponId::bazooka)->range)
            rockets.erase(rockets.begin() + static_cast<std::ptrdiff_t>(i));
        else if (effectNoise() < dt * 40)
            emit(Vec3{float(r.p.x), float(r.height), float(r.p.z)}, floorBelow(r.p, r.height),
                 ParticleKind::smoke, 1, .25);
    }
    for (auto &c : cars)
    {
        if (c.destroyed)
            continue;
        if (c.health <= 0)
        {
            destroyCar(c);
            continue;
        }
        const bool inSight = (c.body.p - position()).length2() < 190 * 190;
        // A damaged engine smokes from under the bonnet.
        if (c.health < .6 && inSight && effectNoise() < dt * (1 - c.health) * 6)
            emit(c.body.p + forward(c.heading()), .8, c.body.roadLevel, ParticleKind::smoke, 1, .6);
        if (c.fireTime <= 0)
            continue;
        // The fire is heard every three seconds for as long as it burns.
        const double burning = c.fireTime + c.safeDrivingTime;
        if (inSight && int(burning / 3) != int((burning + dt) / 3))
            sounds.push_back({"fire", c.body.p, .5});
        const bool driven = controlledCar >= 0 && !transitPassenger() && &c == &cars[controlledCar];
        // Driving steadily fans the flames out; standing still lets them spread. A car the player
        // sits in burns down like any other, rather than burning for ever and then going up the
        // moment he steps out of it.
        const bool fanned = driven && time - c.lastDamageAt > 4 && c.body.v.length() > 2 && c.grounded();
        if (fanned)
            c.safeDrivingTime += dt;
        else
            c.fireTime += dt;
        if (driven && c.safeDrivingTime >= 18)
        {
            c.fireTime = 0;
            c.firePlayerCaused = false;
            c.safeDrivingTime = 0;
        }
        else if (c.fireTime > 12 && !(driven && godMode))
            destroyCar(c);
        if (!c.destroyed && inSight && effectNoise() < dt * 35)
        {
            emit(c.body.p, 1.1 + c.lift, c.body.roadLevel, ParticleKind::fire, 2, 1.6);
            emit(c.body.p, 1.6 + c.lift, c.body.roadLevel, ParticleKind::smoke, 2, 1.4);
        }
    }
    fireClock += dt;
    if (fireClock < .1)
        return;
    double elapsed = std::min(fireClock, .2);
    fireClock = 0;
    for (auto &c : cars)
    {
        if (c.fireTime <= 0 || c.destroyed || (c.body.p - position()).length2() > 100 * 100)
            continue;
        double radius = std::max(c.body.halfW, c.body.halfH) + 1.1;
        for (auto &p : people)
            if (!p.dead && (p.body.p - c.body.p).length2() < radius * radius &&
                std::abs(p.body.height - c.body.height) < 1.8 &&
                blastVisible(c.body.p, c.body.height, p.body.p, p.body.height))
            {
                p.burnPlayerCaused = c.firePlayerCaused || (p.burnUntil > time && p.burnPlayerCaused);
                p.burnUntil = std::max(p.burnUntil, time + 9);
            }
        if (controlledCar < 0 && (player.p - c.body.p).length2() < radius * radius &&
            std::abs(player.height - c.body.height) < 1.8 &&
            blastVisible(c.body.p, c.body.height, player.p, player.height) && !godMode)
            playerBurnUntil = std::max(playerBurnUntil, time + 6);
    }
    for (auto &p : people)
    {
        if (p.dead || p.burnUntil <= time)
            continue;
        // Water above the knee puts a burning person out, as in the managed BurnPerson.
        if (waterDepth(p.body.p, p.body.height - .85) > .35)
        {
            p.burnUntil = 0;
            p.burnPlayerCaused = false;
            continue;
        }
        p.health -= .18 * elapsed;
        p.fear = 2;
        if (p.health <= 0)
            killPerson(p, {}, p.burnPlayerCaused);
        else if ((p.body.p - position()).length2() < 110 * 110)
        {
            const double feet = p.body.height - .85;
            const Vec3 at{float(p.body.p.x), float(feet), float(p.body.p.z)};
            const double floor = floorBelow(p.body.p, feet + .3);
            emit(at + Vec3{0, .65f, 0}, floor, ParticleKind::fire, 2, .6);
            emit(at + Vec3{0, 1.3f, 0}, floor, ParticleKind::smoke, 1, .4);
        }
    }
    if (playerBurnUntil > time && waterDepth(position(), ground()) > .35)
        playerBurnUntil = 0;
    if (playerBurnUntil > time)
        hurt_player(.065 * elapsed);
}
} // namespace Promzona
