#include <catch2/catch.hpp>
#include <common/DateTime.h>
#include <cmath>

TEST_CASE("Calendar minutes round trip without advancing the clock", "[calendar]")
{
    DateTime clock;
    for (int minute = 0; minute < 24 * 60; ++minute)
    {
        CAPTURE(minute);
        REQUIRE(clock.SetTime(minute / 60, minute % 60, 1.f));
        REQUIRE(clock.GetTime() == std::make_pair(minute / 60, minute % 60));
        REQUIRE(clock.m_timeModel.Time < 24.f);

        if (minute > 0)
        {
            clock.m_timeModel.Time = std::nextafter(clock.m_timeModel.Time, 0.f);
            REQUIRE(clock.GetTime() == std::make_pair((minute - 1) / 60, (minute - 1) % 60));
        }
    }
}

TEST_CASE("Calendar changes date only when time reaches midnight", "[calendar]")
{
    DateTime clock;
    REQUIRE(clock.SetTime(23, 59, 1.f));
    const TimeModel before = clock.m_timeModel;
    clock.Update(0);
    REQUIRE(clock.m_timeModel == before);
    clock.Update(60000);
    REQUIRE(clock.GetTime() == std::make_pair(0, 0));
    REQUIRE(clock.m_timeModel.Day == before.Day + 1);
    clock.Update(0);
    REQUIRE(clock.m_timeModel.Day == before.Day + 1);
}

TEST_CASE("Invalid calendar times preserve time and scale", "[calendar]")
{
    DateTime clock;
    REQUIRE(clock.SetTime(12, 30, 2.f));
    REQUIRE(clock.m_timeModel.Time == 12.5f);
    REQUIRE(clock.m_timeModel.TimeScale == 2.f);
    const TimeModel before = clock.m_timeModel;
    REQUIRE_FALSE(clock.SetTime(-1, 0, 5.f));
    REQUIRE_FALSE(clock.SetTime(24, 0, 5.f));
    REQUIRE_FALSE(clock.SetTime(0, -1, 5.f));
    REQUIRE_FALSE(clock.SetTime(0, 60, 5.f));
    REQUIRE(clock.m_timeModel == before);
}
