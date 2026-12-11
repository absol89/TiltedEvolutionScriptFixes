#include "DateTime.h"
#include <cmath>

bool DateTime::operator==(const DateTime& other) const
{
    return m_timeModel == other.m_timeModel;
}

const uint32_t cDayLengthArray[12] = {31u, 28u, 31u, 30u, 31u, 30u, 31u, 31u, 30u, 31u, 30u, 31u};

uint32_t DateTime::GetNumberOfDaysByMonthIndex(int aIndex)
{
    return cDayLengthArray[aIndex % 12];
}

bool DateTime::SetTime(int aHours, int aMinutes, float aScale) noexcept
{
    if (aHours < 0 || aHours >= 24 || aMinutes < 0 || aMinutes >= 60)
        return false;

    m_timeModel.Time = static_cast<float>(aHours * 60 + aMinutes) / 60.f;
    m_timeModel.TimeScale = aScale;
    return true;
}

std::pair<int, int> DateTime::GetTime() const noexcept
{
    // Use the same float boundary as SetTime. Multiplying back by 60 can
    // land just below a whole minute, but the clock must never round ahead.
    int minutes = static_cast<int>(std::round(m_timeModel.Time * 60.f));
    if (static_cast<float>(minutes) / 60.f > m_timeModel.Time)
        --minutes;

    return {minutes / 60, minutes % 60};
}

void DateTime::Update(uint64_t aDeltaTick)
{
    AddHours(GetDeltaTime(aDeltaTick));
}

void DateTime::AddHours(float aHours)
{
    m_timeModel.Time += aHours;

    m_timeModel.Day += static_cast<uint32_t>(m_timeModel.Time / 24.f);
    m_timeModel.Time = std::fmod(m_timeModel.Time, 24.f);

    while (m_timeModel.Day > GetNumberOfDaysByMonthIndex(m_timeModel.Month))
    {
        m_timeModel.Day -= GetNumberOfDaysByMonthIndex(m_timeModel.Month);
        m_timeModel.Month++;
    }
    m_timeModel.Year += m_timeModel.Month / 12;
    m_timeModel.Month %= 12;
}

float DateTime::GetDeltaTime(uint64_t aDeltaTick) const noexcept
{
    float deltaSeconds = static_cast<float>(aDeltaTick) / 1000.f;
    return (deltaSeconds * (m_timeModel.TimeScale * 0.00027777778f));
}

float DateTime::GetTimeInDays() const noexcept
{
    float totalDays = static_cast<float>(m_timeModel.Year) * 365.f;
    for (uint32_t i = 0u; i < m_timeModel.Month; i++)
        totalDays += GetNumberOfDaysByMonthIndex(i);
    totalDays += m_timeModel.Day;
    totalDays += (m_timeModel.Time / 24.f);
    return totalDays;
}
