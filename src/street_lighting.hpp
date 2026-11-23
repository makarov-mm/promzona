#pragma once
#include "headlights.hpp"

namespace Promzona
{
    struct LightBlocker
    {
        Vec3 centre, half_size, forward;
    };

    struct RainCover
    {
        Vec3 centre, half_size;
    };

    // Static bounds are built once per city. Both selections have a fixed shader budget.
    class StreetLighting
    {
        std::vector<LightBlocker> buildings_;
        std::vector<RainCover> roofs_;

    public:
        std::array<LightBlocker, 12> blockers;
        std::array<RainCover, 12> covers;
        int blocker_count{}, cover_count{}, lamp_index{-1};

        void prepare(const World &world)
        {
            buildings_.clear();
            roofs_.clear();

            for (const Building &b : world.buildings)
            {
                const float ground = static_cast<float>(world.terrain.height(b.p));

                const Vec3 half{
                    .x = static_cast<float>(b.half.x),
                    .y = static_cast<float>(b.height * .5),
                    .z = static_cast<float>(b.half.z)
                };

                buildings_.push_back({
                    .centre = {
                        .x = static_cast<float>(b.p.x), 
                        .y = ground + half.y, 
                        .z = static_cast<float>(b.p.z)}, 
                    .half_size = half, 
                    .forward = {
                        .x = 0, 
                        .y = 0,
                        .z = 1
                    }});

                if (b.kind != BuildingKind::apartment)
                    continue;

                const Vec2 n = entranceNormal(b.half);
                const double depth = n.x ? b.half.x : b.half.z;
                const auto [x, z] = b.p + n * (depth + .52);

                roofs_.push_back(
                    {
                        .centre = {
                            .x = static_cast<float>(x), 
                            .y = ground + 2.53f, 
                            .z = static_cast<float>(z)}, 
                        .half_size = {
                            .x = n.x ? .60f : 1.11f, 
                            .y = 0, 
                            .z = n.z ? .60f : 1.11f
                        }});
            }

            for (const Vec2 sign : world.busStops)
            {
                const Vec2 p = World::shelter(sign);

                roofs_.push_back(RainCover{
                    .centre = {
                        .x = static_cast<float>(p.x),
                        .y = static_cast<float>(world.terrain.height(p)) + 2.40f,
                        .z = static_cast<float>(p.z)},
                    .half_size = {
                        .x = .56f, 
                        .y = 0,
                        .z = 1.47f
                    }});
            }
        }

        void update(const World &world, Vec3 eye, const HeadlightSelection &lights)
        {
            auto distance_squared = [](Vec3 a, Vec3 b) { return dot(a - b, a - b); };

            auto insert = [](auto &items, auto &scores, int &count, auto item, float score)
            {
                const auto at = std::lower_bound(scores.begin(), scores.begin() + count, score);
                const auto index = static_cast<size_t>(at - scores.begin());

                if (index == items.size())
                    return;

                count = std::min(count + 1, int(items.size()));
                std::move_backward(items.begin() + index, items.begin() + count - 1, items.begin() + count);
                std::move_backward(at, scores.begin() + count - 1, scores.begin() + count);
                scores[index] = score;
                items[index] = item;
            };

            std::array<float, 12> scores{};
            cover_count = 0;

            if (world.rain > .001 || world.wetness > .001)
                for (const auto &roof : roofs_)
                {
                    const float d = distance_squared(eye, roof.centre);
                    if (d < 65.f * 65.f)
                        insert(covers, scores, cover_count, roof, d);
                }

            blocker_count = 0;
            lamp_index = -1;
            float closest = std::numeric_limits<float>::max();

            for (size_t i = 0; i < lights.slots.size(); ++i)
            {
                const HeadlightSelection::Slot slot = lights.slots[i];

                if (slot.car < 0 || slot.intensity < .1f)
                    continue;

                const auto &body = world.cars[slot.car].body;
                const float d = distance_squared(eye, {
                    .x = static_cast<float>(body.p.x), 
                    .y = static_cast<float>(body.height), 
                    .z = static_cast<float>(body.p.z)
                });

                if (d < closest)
                {
                    lamp_index = static_cast<int>(i) * 2;
                    closest = d;
                }
            }

            if (lamp_index < 0)
                return;

            const int source = lights.slots[lamp_index / 2].car;
            const auto &car = world.cars[source];
            const auto f = forward(car.heading());

            const Vec3 axis{
                .x = static_cast<float>(f.x), 
                .y = 0, 
                .z = static_cast<float>(f.z)
            };

            const Vec3 origin = Vec3{
                .x = static_cast<float>(car.body.p.x), 
                .y = static_cast<float>(car.body.height), 
                .z = static_cast<float>(car.body.p.z)
            } + axis * static_cast<float>(car.body.halfH);

            auto consider = [&](const LightBlocker &box)
            {
                const Vec3 delta = box.centre - origin;
                const float radius = std::hypot(box.half_size.x, box.half_size.z);
                const float along = dot(delta, axis);
                const float side = std::abs(delta.x * axis.z - delta.z * axis.x);

                if (along + radius < 0 || along - radius > 34 || side > radius + 1.f + .85f * std::max(along, 0.f))
                    return;

                insert(blockers, scores, blocker_count, box, std::max(0.f, along - radius) + side * .2f);
            };

            for (const auto &box : buildings_)
                consider(box);

            for (size_t i = 0; i < world.cars.size(); ++i)
            {
                if (static_cast<int>(i) == source)
                    continue;

                const Car &other = world.cars[i];
                const Body &body = other.body;

                if ((body.p - car.body.p).length2() > 45 * 45)
                    continue;

                const auto [x, z] = forward(other.heading());
                const float h = static_cast<float>(body.verticalExtent);

                consider({
                    .centre = {
                        .x = static_cast<float>(body.p.x),
                        .y = static_cast<float>(body.height - .8) + .12f + h * .47f, 
                        .z = static_cast<float>(body.p.z)},
                    .half_size = {
                        .x = static_cast<float>(body.halfW) * .92f, 
                        .y = h * .45f, 
                        .z = static_cast<float>(body.halfH) * .93f},
                    .forward = {
                        .x = static_cast<float>(x), 
                        .y = 0, 
                        .z = static_cast<float>(z)
                    }});
            }
        }
    };
}
