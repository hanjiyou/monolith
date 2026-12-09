#include "../MonolithPIEModel.h"

namespace
{
std::vector<std::string> Errors;
void Require(bool Value, const char* Message) { if (!Value) Errors.emplace_back(Message); }

void CheckModel()
{
	using namespace MonolithPIEModel;
	Errors.clear();
	FSchedule Plan;
	Plan.Start({{EOp::KeyDown, "W"}, {EOp::Wait, "", 0, 0, 0.2}, {EOp::KeyUp, "W"}});
	const auto Press = Plan.Advance(10.0);
	Require(Press && Press->Op == EOp::KeyDown, "press first");
	Require(!Plan.Advance(10.0), "same world time cannot advance twice");
	Require(!Plan.Advance(9.9), "backward world time cannot consume a step");
	Require(!Plan.Advance(10.1), "wait starts on its own world step");
	Require(!Plan.Advance(10.2) && Plan.StepIndex() == 1, "wait uses game seconds");
	Require(!Plan.Advance(10.31) && Plan.StepIndex() == 2, "wait completion does not dispatch release in same step");
	const auto Release = Plan.Advance(10.4);
	Require(Release && Release->Op == EOp::KeyUp && Plan.Complete(), "release after hold");
	Require(!Plan.Advance(11.0), "complete plan does not repeat inputs");
	Plan.Start({{EOp::Wait, "", 0, 0, 0}, {EOp::KeyDown, "SpaceBar"}});
	Require(!Plan.Advance(0) && !Plan.Advance(0.1), "zero wait crosses world steps");
	Require(Plan.Advance(0.2).has_value(), "next step after zero wait");
	FStep Until; Until.Op = EOp::WaitUntil; Until.Seconds = 0.5;
	Plan.Start({Until, {EOp::KeyUp, "W"}});
	Require(!Plan.Advance(20.0, false) && !Plan.FailedCondition(), "unknown observation keeps waiting");
	Require(Plan.Advance(20.2, true)->Op == EOp::WaitUntil && Plan.StepIndex() == 1, "condition has an explicit satisfaction receipt");
	Require(Plan.Advance(20.3)->Op == EOp::KeyUp, "condition completion does not consume next input in the same tick");
	Plan.Start({Until}); Plan.Advance(30.0, false); Plan.Advance(30.6, false);
	Require(Plan.FailedCondition() && !Plan.Complete(), "condition timeout is failure, never successful completion");
	FStep Move; Move.Op = EOp::MoveTo;
	Plan.Start({Move, {EOp::KeyDown, "SpaceBar"}});
	Require(!Plan.Advance(40.0) && Plan.StepIndex() == 0, "navigation keeps its schedule slot until feedback converges");
	Require(!Plan.Advance(40.0, true), "same tick cannot complete navigation");
	Require(Plan.Advance(40.1, true)->Op == EOp::MoveTo && Plan.StepIndex() == 1, "navigation completion does not dispatch next input");
	Require(NavigationExpired(45.0, 40.0, 5.0) && !NavigationExpired(44.9, 40.0, 5.0), "deadline uses game time");
	Require(DirectionKeys(16, false) == std::array<bool, 4>{}, "forward-only waits for steering");
	Require(DirectionKeys(14, false) == std::array<bool, 4>{true, false, false, false}, "forward inside steering cone");
	Require(DirectionKeys(145, true) == std::array<bool, 4>{false, true, false, true}, "strafe projects onto local axes");
	Require(DirectionKeys(-90, true) == std::array<bool, 4>{false, false, true, false}, "left is negative yaw error");
	FNavigationStep Nav;
	Nav.MaxMouseDelta = 4;
	FNavigationFeedback Feedback;
	Require(Feedback.Mouse(90, 0, 2, Nav) == 1, "automatic gain probes one unit first");
	Require(Feedback.Mouse(91, -1, 2, Nav) == -4, "inverted MouseX is detected and limited");
	Require(Feedback.Mouse(1, 4, 2, Nav) == 0, "mouse zeros while inside tolerance");
	Require(!Feedback.Settled(true) && !Feedback.Settled(false) && !Feedback.Settled(true) && Feedback.Settled(true),
		"two consecutive samples are required to settle yaw");
	Nav.YawGain = 0.5;
	double Yaw = 170, ObservedDelta = 0;
	for (int Tick = 0; Tick < 32; ++Tick)
	{
		const double Error = std::remainder(-175.0 - Yaw, 360.0);
		const double Input = Feedback.Mouse(Error, ObservedDelta, 2, Nav);
		ObservedDelta = Input * *Nav.YawGain;
		Yaw = std::remainder(Yaw + ObservedDelta, 360);
	}
	Require(std::abs(std::remainder(-175.0 - Yaw, 360.0)) <= 2, "bounded closed loop converges across +/-180 degrees");
	TRing<int> Ring(3);
	for (int I = 1; I <= 5; ++I) Ring.Append(I);
	auto Page = Ring.Read(0, 2);
	Require(Page.Gap && Page.Oldest == 3 && Page.Latest == 5, "overflow reports original sequence gap");
	Require(Page.More && Page.Cursor == 4 && Page.Records[0].Value == 3, "bounded first cursor page");
	Page = Ring.Read(Page.Cursor, 2);
	Require(!Page.Gap && !Page.More && Page.Records.size() == 1 && Page.Records[0].Value == 5, "cursor resumes without duplicates");
	Require(Ring.Read(6, 2).InvalidCursor, "future cursor is rejected");
	Require(Ring.Read(5, 2).Records.empty(), "poll alone creates no evidence");
}
}

#ifdef MONOLITH_PIE_STANDALONE_TEST
#include <iostream>
int main()
{
	CheckModel();
	for (const auto& Error : Errors) std::cerr << Error << '\n';
	if (Errors.empty()) std::cout << "MonolithPIE model checks passed\n";
	return Errors.empty() ? 0 : 1;
}
#elif WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMonolithPIEModelTest, "Monolith.PIE.Model.ScheduleAndEvidenceCursors",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMonolithPIEModelTest::RunTest(const FString&)
{
	CheckModel();
	for (const auto& Error : Errors) AddError(UTF8_TO_TCHAR(Error.c_str()));
	return Errors.empty();
}
#endif
