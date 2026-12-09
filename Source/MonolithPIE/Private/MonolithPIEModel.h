#pragma once

// Deliberately engine-independent: exercise scheduling and evidence cursors without touching PIE.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace MonolithPIEModel
{
enum class EOp { KeyDown, KeyUp, Axis, MouseDelta, Wait, WaitUntil, FaceYaw, MoveTo };

inline bool IsNavigation(EOp Op) { return Op == EOp::FaceYaw || Op == EOp::MoveTo; }

struct FNavigationStep
{
	std::array<std::string, 4> MoveKeys; // Forward, backward, left, right.
	double X = 0, Y = 0, Yaw = 0;
	std::optional<double> Z, FinalYaw, YawGain;
	double ToleranceCm = 15, YawTolerance = 2, MaxMouseDelta = 32;
	bool Strafe = false;
};

inline bool NavigationExpired(double WorldTime, double Started, double Timeout)
{
	return WorldTime - Started >= Timeout;
}

inline std::array<bool, 4> DirectionKeys(double HeadingError, bool Strafe)
{
	if (!Strafe) return {std::abs(HeadingError) <= 15, false, false, false};
	const double Radians = HeadingError * (3.14159265358979323846 / 180);
	const double Forward = std::cos(Radians), Right = std::sin(Radians);
	return {Forward > 0.5, Forward < -0.5, Right < -0.5, Right > 0.5};
}

struct FNavigationFeedback
{
	double PreviousMouse = 0, Probe = 1;
	std::optional<double> LearnedGain, ArrivalDistance;
	int SettledTicks = 0;

	double Mouse(double Error, double ObservedYawDelta, double Tolerance, const FNavigationStep& Step)
	{
		if (!Step.YawGain && !LearnedGain && PreviousMouse != 0)
		{
			const double Gain = ObservedYawDelta / PreviousMouse;
			if (std::isfinite(Gain) && std::abs(Gain) >= 1e-6) LearnedGain = Gain;
			else Probe = std::min(2 * Probe, Step.MaxMouseDelta);
		}
		const auto Gain = Step.YawGain ? Step.YawGain : LearnedGain;
		PreviousMouse = std::abs(Error) <= Tolerance ? 0 :
			Gain ? std::clamp(0.75 * (Error / *Gain), -Step.MaxMouseDelta, Step.MaxMouseDelta) :
				std::copysign(std::min(Probe, Step.MaxMouseDelta), Error);
		return PreviousMouse;
	}

	bool Settled(bool InTolerance)
	{
		SettledTicks = InTolerance ? SettledTicks + 1 : 0;
		return SettledTicks >= 2;
	}
};

struct FStep
{
	EOp Op = EOp::Wait;
	std::string Key;
	double Value = 0;
	double Y = 0;
	double Seconds = 0;
	std::string Path, Comparison, ExpectedString;
	int ValueType = 0; // 0 bool, 1 number, 2 string; exists has no expected value.
	double ExpectedNumber = 0;
	bool ExpectedBool = false;
	FNavigationStep Navigation;
};

/** At most one authored step per advancing target-world tick. A wait consumes real world advancement. */
class FSchedule
{
public:
	void Start(std::vector<FStep> InSteps)
	{
		Steps = std::move(InSteps);
		Index = 0;
		HasTime = Waiting = TimedOut = false;
	}
	const FStep* Current() const { return Complete() ? nullptr : &Steps[Index]; }
	std::optional<FStep> Advance(double WorldTime, bool ConditionMet = false)
	{
		if (!std::isfinite(WorldTime) || (HasTime && WorldTime <= LastTime) || Complete()) return {};
		HasTime = true;
		LastTime = WorldTime;
		const FStep& Step = Steps[Index];
		if (IsNavigation(Step.Op) && !ConditionMet) return {};
		if (Step.Op == EOp::WaitUntil)
		{
			if (ConditionMet) { FStep Satisfied = Step; ++Index; Waiting = false; return Satisfied; }
			if (!Waiting) { Waiting = true; Until = WorldTime + Step.Seconds; }
			else if (WorldTime >= Until) TimedOut = true;
			return {};
		}
		if (Step.Op == EOp::Wait)
		{
			if (!Waiting) { Waiting = true; Until = WorldTime + Step.Seconds; }
			else if (WorldTime >= Until) { Waiting = false; ++Index; }
			return {};
		}
		++Index;
		return Step;
	}
	bool Complete() const { return Index >= Steps.size(); }
	bool FailedCondition() const { return TimedOut; }
	std::size_t StepIndex() const { return Index; }
private:
	std::vector<FStep> Steps;
	std::size_t Index = 0;
	double LastTime = 0, Until = 0;
	bool HasTime = false, Waiting = false, TimedOut = false;
};

template<typename T> class TRing
{
public:
	struct FRecord { std::uint64_t Sequence; T Value; };
	struct FPage
	{
		std::vector<FRecord> Records;
		std::uint64_t Cursor = 0, Oldest = 0, Latest = 0;
		bool Gap = false, More = false, InvalidCursor = false;
	};
	explicit TRing(std::size_t InCapacity = 128) : Capacity(std::max<std::size_t>(1, InCapacity)) {}
	std::uint64_t Append(T Value)
	{
		const auto Sequence = ++LastSequence;
		Records.push_back({Sequence, std::move(Value)});
		if (Records.size() > Capacity) Records.pop_front();
		return Sequence;
	}
	FPage Read(std::uint64_t After, std::size_t Limit) const
	{
		FPage Page;
		Page.Cursor = After;
		Page.Latest = LastSequence;
		Page.Oldest = Records.empty() ? 0 : Records.front().Sequence;
		if (After > LastSequence) { Page.InvalidCursor = true; return Page; }
		Page.Gap = Page.Oldest > 0 && After < Page.Oldest - 1;
		for (const auto& Record : Records)
		{
			if (Record.Sequence <= After) continue;
			if (Page.Records.size() == Limit) { Page.More = true; break; }
			Page.Records.push_back(Record);
			Page.Cursor = Record.Sequence;
		}
		return Page;
	}
	std::uint64_t Latest() const { return LastSequence; }
private:
	std::size_t Capacity;
	std::uint64_t LastSequence = 0;
	std::deque<FRecord> Records;
};
}
