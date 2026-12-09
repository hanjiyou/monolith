#include "MonolithPIEActions.h"
#include "MonolithPIEModel.h"
#include "MonolithPIEObservationProvider.h"
#include "MonolithPIEService.h"
#include "MonolithPIEWriter.h"
#include "MonolithPIEReflectionProvider.h"
#include "MonolithParamSchema.h"

#include "Components/SkeletalMeshComponent.h"
#include "Animation/AnimInstance.h"
#include "Containers/Ticker.h"
#include "Editor.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/GameViewportClient.h"
#include "Engine/LocalPlayer.h"
#include "Engine/World.h"
#include "Features/IModularFeatures.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/PawnMovementComponent.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/PlayerInput.h"
#include "GameFramework/PlayerState.h"
#include "GenericPlatform/GenericPlatformInputDeviceMapper.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "InputKeyEventArgs.h"
#include "InputCoreTypes.h"
#include "LevelEditor.h"
#include "Misc/Guid.h"
#include "Misc/EngineVersion.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "Runtime/Launch/Resources/Version.h"
#include "Serialization/JsonSerializer.h"
#include "Slate/SceneViewport.h"
#include "SLevelViewport.h"
#include <limits>

namespace
{
using namespace MonolithPIEModel;
constexpr int32 MaxTargets = 256, MaxSessions = 16, MaxActiveSessions = 4, MaxObservers = 8;
constexpr int32 MaxRowCharacters = 65536;
constexpr TCHAR ScenarioSchema[] = TEXT("monolith.pie.scenario.v1");
constexpr TCHAR ImplementationVersion[] = TEXT("0.3.0");

FMonolithActionResult Invalid(const FString& Error) { return FMonolithActionResult::Error(Error, -32602); }
TSharedPtr<FJsonObject> Object() { return MakeShared<FJsonObject>(); }
FString Encode(const TSharedPtr<FJsonObject>& Json)
{
	FString Text;
	if (!FJsonSerializer::Serialize(Json.ToSharedRef(), TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Text))) return {};
	return Text;
}
bool String(const TSharedPtr<FJsonObject>& Json, const TCHAR* Name, FString& Out)
{
	const auto Value = Json.IsValid() ? Json->TryGetField(Name) : nullptr;
	return Value.IsValid() && Value->Type == EJson::String && Value->TryGetString(Out) && !Out.IsEmpty() && Out.Len() <= 256;
}
bool Number(const TSharedPtr<FJsonObject>& Json, const TCHAR* Name, double Default, double Min, double Max, double& Out)
{
	Out = Default;
	if (!Json->HasField(Name)) return true;
	const auto Value = Json->TryGetField(Name);
	return Value.IsValid() && Value->Type == EJson::Number && Value->TryGetNumber(Out) && FMath::IsFinite(Out) && Out >= Min && Out <= Max;
}
bool StringArray(const TSharedPtr<FJsonObject>& Json, const TCHAR* Name, int32 Limit, TArray<FString>& Out)
{
	if (!Json->HasField(Name)) return true;
	const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
	if (!Json->TryGetArrayField(Name, Values) || !Values || Values->Num() > Limit) return false;
	for (const auto& Value : *Values)
	{
		FString Text;
		if (!Value.IsValid() || Value->Type != EJson::String || !Value->TryGetString(Text) || Text.IsEmpty() || Text.Len() > 256 || Out.Contains(Text)) return false;
		Out.Add(Text);
	}
	return true;
}
TArray<TSharedPtr<FJsonValue>> Strings(std::initializer_list<const TCHAR*> Values)
{
	TArray<TSharedPtr<FJsonValue>> Out;
	for (const auto* Value : Values) Out.Add(MakeShared<FJsonValueString>(Value));
	return Out;
}
TSharedPtr<FJsonObject> Vector(const FVector& Value)
{
	auto Out = Object();
	if (!FMath::IsFinite(Value.X) || !FMath::IsFinite(Value.Y) || !FMath::IsFinite(Value.Z))
	{
		Out->SetStringField(TEXT("status"), TEXT("non_finite"));
		return Out;
	}
	Out->SetNumberField(TEXT("x"), Value.X); Out->SetNumberField(TEXT("y"), Value.Y); Out->SetNumberField(TEXT("z"), Value.Z);
	return Out;
}

struct FTarget
{
	FString Id;
	TWeakObjectPtr<UWorld> World;
	TWeakObjectPtr<APlayerController> Controller;
	TWeakObjectPtr<APawn> Pawn;
	TSharedPtr<FJsonObject> Identity;
	bool Valid() const
	{
		return World.IsValid() && World->WorldType == EWorldType::PIE && !World->bIsTearingDown &&
			Controller.IsValid() && Pawn.IsValid() && Controller->GetWorld() == World.Get() &&
			Pawn->GetWorld() == World.Get() && Controller->GetPawn() == Pawn.Get();
	}
	bool LocalInput() const { return Valid() && Controller->IsLocalController() && Controller->GetLocalPlayer() && Controller->PlayerInput; }
};

struct FSession
{
	FString Id, Token, State = TEXT("ready"), Reason, Directory;
	FTarget Primary;
	TArray<FTarget> Observers;
	TArray<FString> Providers;
	TSharedPtr<FJsonObject> ProviderOptions;
	TSharedPtr<FJsonObject> LastFrame;
	bool Control = false, CompleteAfterPost = false, LastBindingHealthy = true;
	double OpenWall = 0, WallLimit = 60, GameStart = 0, ObserveDuration = 5, LastWorldTime = 0, LastPostTime = -1, LastSampleTime = -1, SampleInterval = 1.0 / 30.0;
	uint64 WorldSteps = 0, Samples = 0, WriterDropped = 0;
	FSchedule Schedule;
	TSet<FKey> HeldKeys;
	TMap<FKey, double> Axes;
	TSet<FKey> NavigationKeys;
	FNavigationFeedback Navigation;
	std::optional<double> NavigationStart;
	double NavigationPreviousYaw = 0;
	bool NavigationMousePending = false;
	TRing<TSharedPtr<FJsonObject>> Ring{256};
	TUniquePtr<FMonolithPIEWriter> Writer;
	TArray<TSharedPtr<FJsonValue>> Cleanup;
	bool Active() const { return State == TEXT("ready") || State == TEXT("running"); }
};

TMap<FName, TFunction<bool()>> ExternalActivity;

bool ParseNavigation(const TSharedPtr<FJsonObject>& Json, const FString& Op, const TMap<FString, FString>& Bindings,
	const TSet<FKey>& Down, TSet<FString>& Allowed, FStep& Step, FString& Error)
{
	constexpr double Limit = std::numeric_limits<double>::max();
	const bool Move = Op == TEXT("move_to");
	Step.Op = Move ? EOp::MoveTo : EOp::FaceYaw;
	auto& Nav = Step.Navigation;
	Allowed.Append({TEXT("timeout_game_seconds"), TEXT("max_mouse_delta_per_tick"), TEXT("yaw_gain")});
	if (!Json->HasField(TEXT("timeout_game_seconds")) || !Number(Json, TEXT("timeout_game_seconds"), 0, 0, 600, Step.Seconds)
		|| Step.Seconds <= 0 || !Number(Json, TEXT("max_mouse_delta_per_tick"), 32, 0, 10000, Nav.MaxMouseDelta)
		|| Nav.MaxMouseDelta <= 0)
	{
		Error = TEXT("navigation requires timeout_game_seconds in (0,600] and max_mouse_delta_per_tick in (0,10000]");
		return false;
	}
	if (Json->HasField(TEXT("yaw_gain")))
	{
		double Gain;
		if (!Number(Json, TEXT("yaw_gain"), 0, -Limit, Limit, Gain) || Gain == 0)
		{ Error = TEXT("yaw_gain must be finite and nonzero"); return false; }
		Nav.YawGain = Gain;
	}
	const FString* Mouse = Bindings.Find(TEXT("mouse_x"));
	if (!Mouse || FKey(**Mouse) != EKeys::MouseX)
	{ Error = TEXT("navigation requires binding mouse_x to MouseX"); return false; }
	if (!Move)
	{
		Allowed.Append({TEXT("target_yaw"), TEXT("tolerance_deg")});
		if (!Json->HasField(TEXT("target_yaw")) || !Number(Json, TEXT("target_yaw"), 0, -Limit, Limit, Nav.Yaw) ||
			!Number(Json, TEXT("tolerance_deg"), 2, 0, Limit, Nav.YawTolerance) || Nav.YawTolerance <= 0)
		{ Error = TEXT("face_yaw requires finite target_yaw and positive tolerance_deg"); return false; }
		return true;
	}
	Allowed.Append({TEXT("target_location"), TEXT("tolerance_cm"), TEXT("final_yaw"), TEXT("final_yaw_tolerance_deg"), TEXT("allow_strafe")});
	const TSharedPtr<FJsonObject>* Location = nullptr;
	if (!Json->TryGetObjectField(TEXT("target_location"), Location) || !Location || !(*Location).IsValid() ||
		!(*Location)->HasField(TEXT("x")) || !(*Location)->HasField(TEXT("y")) ||
		!Number(*Location, TEXT("x"), 0, -Limit, Limit, Nav.X) || !Number(*Location, TEXT("y"), 0, -Limit, Limit, Nav.Y) ||
		(*Location)->Values.Num() != ((*Location)->HasField(TEXT("z")) ? 3 : 2))
	{ Error = TEXT("move_to target_location requires finite x/y and may contain z"); return false; }
	if ((*Location)->HasField(TEXT("z")))
	{
		double Z;
		if (!Number(*Location, TEXT("z"), 0, -Limit, Limit, Z)) { Error = TEXT("target_location.z must be finite"); return false; }
		Nav.Z = Z;
	}
	if (!Number(Json, TEXT("tolerance_cm"), 15, 0, Limit, Nav.ToleranceCm) || Nav.ToleranceCm <= 0 ||
		!Number(Json, TEXT("final_yaw_tolerance_deg"), 2, 0, Limit, Nav.YawTolerance) || Nav.YawTolerance <= 0)
	{ Error = TEXT("move_to tolerances must be positive and finite"); return false; }
	if (Json->HasField(TEXT("final_yaw")))
	{
		double Yaw;
		if (!Number(Json, TEXT("final_yaw"), 0, -Limit, Limit, Yaw)) { Error = TEXT("final_yaw must be finite"); return false; }
		Nav.FinalYaw = Yaw;
	}
	if (Json->HasField(TEXT("allow_strafe")))
	{
		const auto Field = Json->TryGetField(TEXT("allow_strafe"));
		if (!Field || Field->Type != EJson::Boolean) { Error = TEXT("allow_strafe must be a bool"); return false; }
		Nav.Strafe = Field->AsBool();
	}
	const TCHAR* MoveBindings[] = {TEXT("forward"), TEXT("backward"), TEXT("left"), TEXT("right")};
	TSet<FKey> Keys;
	for (int32 Index = 0; Index < (Nav.Strafe ? 4 : 1); ++Index)
	{
		const FString* Name = Bindings.Find(MoveBindings[Index]);
		const FKey Key = Name ? FKey(**Name) : FKey();
		if (!Key.IsValid() || !Key.IsDigital() || Key.IsDeprecated() || Key.IsTouch() || Key.IsGesture() ||
			Keys.Contains(Key) || Down.Contains(Key))
		{
			Error = FString::Printf(TEXT("move_to requires an unheld, distinct digital binding: %s"), MoveBindings[Index]);
			return false;
		}
		Keys.Add(Key);
		Nav.MoveKeys[Index] = TCHAR_TO_UTF8(**Name);
	}
	return true;
}

bool ParseSteps(const TSharedPtr<FJsonObject>& Params, std::vector<FStep>& Steps, FString& Error)
{
	FString Schema;
	if (!String(Params, TEXT("schema"), Schema) || Schema != ScenarioSchema)
	{
		Error = TEXT("schema must be monolith.pie.scenario.v1"); return false;
	}
	const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
	if (!Params->TryGetArrayField(TEXT("steps"), Values) || !Values || Values->Num() < 1 || Values->Num() > 256)
	{
		Error = TEXT("steps must contain 1..256 typed steps"); return false;
	}
	TMap<FString, FString> Bindings;
	if (Params->HasField(TEXT("bindings")))
	{
		const TSharedPtr<FJsonObject>* Profile = nullptr;
		if (!Params->TryGetObjectField(TEXT("bindings"), Profile) || (*Profile)->Values.Num() > 64) { Error = TEXT("bindings must be an object with up to 64 key bindings"); return false; }
		for (const auto& Entry : (*Profile)->Values)
		{
			const FString Symbol(*Entry.Key); FString KeyName;
			if (Symbol.IsEmpty() || Symbol.Len() > 64 || Entry.Value->Type != EJson::String || !Entry.Value->TryGetString(KeyName) || KeyName.Len() > 64 || !FKey(*KeyName).IsValid())
				{ Error = TEXT("invalid symbolic key binding"); return false; }
			Bindings.Add(Symbol, KeyName);
		}
	}
	TSet<FKey> Down;
	for (const auto& Value : *Values)
	{
		if (!Value.IsValid() || Value->Type != EJson::Object) { Error = TEXT("each step must be an object"); return false; }
		const auto Json = Value->AsObject();
		FString Op, Name;
		if (!String(Json, TEXT("op"), Op)) { Error = TEXT("step op is required"); return false; }
		FStep Step;
		TSet<FString> Allowed{TEXT("op")};
		if (Op == TEXT("wait"))
		{
			Allowed.Add(TEXT("game_seconds"));
			if (!Json->HasField(TEXT("game_seconds")) || !Number(Json, TEXT("game_seconds"), 0, 0, 60, Step.Seconds))
				{ Error = TEXT("wait requires finite game_seconds in [0,60]"); return false; }
			Step.Op = EOp::Wait;
		}
		else if (Op == TEXT("wait_until"))
		{
			Allowed.Append({TEXT("path"), TEXT("compare"), TEXT("value"), TEXT("timeout_game_seconds")});
			FString Path, Comparison;
			if (!String(Json, TEXT("path"), Path) || !Path.StartsWith(TEXT("/")) || !String(Json, TEXT("compare"), Comparison) ||
				!Number(Json, TEXT("timeout_game_seconds"), 5, 0.001, 60, Step.Seconds) ||
				!TSet<FString>{TEXT("eq"),TEXT("gt"),TEXT("gte"),TEXT("lt"),TEXT("lte"),TEXT("exists")}.Contains(Comparison))
				{ Error = TEXT("wait_until requires JSON pointer path, comparison and bounded game timeout"); return false; }
			Step.Op = EOp::WaitUntil; Step.Path = TCHAR_TO_UTF8(*Path); Step.Comparison = TCHAR_TO_UTF8(*Comparison);
			if (Comparison != TEXT("exists"))
			{
				const auto Expected = Json->TryGetField(TEXT("value"));
				if (!Expected) { Error = TEXT("wait_until requires value"); return false; }
				if (Expected->Type == EJson::Boolean && Comparison == TEXT("eq")) { Step.ValueType = 0; Step.ExpectedBool = Expected->AsBool(); }
				else if (Expected->Type == EJson::Number && FMath::IsFinite(Expected->AsNumber())) { Step.ValueType = 1; Step.ExpectedNumber = Expected->AsNumber(); }
				else if (Expected->Type == EJson::String && Comparison == TEXT("eq") && Expected->AsString().Len() <= 256) { Step.ValueType = 2; Step.ExpectedString = TCHAR_TO_UTF8(*Expected->AsString()); }
				else { Error = TEXT("wait_until value must match a supported scalar comparison"); return false; }
			}
		}
		else if (Op == TEXT("mouse_delta"))
		{
			Allowed.Append({TEXT("x"), TEXT("y")});
			if (!Number(Json, TEXT("x"), 0, -10000, 10000, Step.Value) || !Number(Json, TEXT("y"), 0, -10000, 10000, Step.Y))
				{ Error = TEXT("mouse_delta x/y must be finite and bounded"); return false; }
			Step.Op = EOp::MouseDelta;
		}
		else if (Op == TEXT("face_yaw") || Op == TEXT("move_to"))
		{
			if (!ParseNavigation(Json, Op, Bindings, Down, Allowed, Step, Error)) return false;
		}
		else if (Op == TEXT("key_down") || Op == TEXT("key_up") || Op == TEXT("tap") || Op == TEXT("set_axis"))
		{
			Allowed.Add(TEXT("key"));
			Allowed.Add(TEXT("binding"));
			if (Json->HasField(TEXT("binding")))
			{
				FString Symbol;
				if (Json->HasField(TEXT("key")) || !String(Json, TEXT("binding"), Symbol) || !Bindings.Contains(Symbol)) { Error = TEXT("binding must resolve exactly and cannot be combined with key"); return false; }
				Name = Bindings[Symbol];
			}
			else if (!String(Json, TEXT("key"), Name) || Name.Len() > 64) { Error = TEXT("step requires a bounded FKey name"); return false; }
			const FKey Key(*Name);
			if (!Key.IsValid() || Key.IsDeprecated() || Key.IsTouch() || Key.IsGesture()) { Error = TEXT("unsupported or invalid FKey"); return false; }
			Step.Key = TCHAR_TO_UTF8(*Name);
			if (Op == TEXT("set_axis"))
			{
				Allowed.Add(TEXT("value"));
				if (!Key.IsAxis1D() || Key == EKeys::MouseX || Key == EKeys::MouseY || !Json->HasField(TEXT("value")) || !Number(Json, TEXT("value"), 0, -1, 1, Step.Value))
					{ Error = TEXT("set_axis requires a non-mouse 1D axis and a value in [-1,1]; use mouse_delta for MouseX/Y"); return false; }
				Step.Op = EOp::Axis;
			}
			else
			{
				if (!Key.IsDigital()) { Error = TEXT("digital steps require a digital FKey"); return false; }
				if (Op == TEXT("key_up"))
				{
					if (!Down.Contains(Key)) { Error = TEXT("key_up may release only a key pressed by this plan"); return false; }
					Down.Remove(Key); Step.Op = EOp::KeyUp;
				}
				else
				{
					if (Down.Contains(Key)) { Error = TEXT("key already held in this plan"); return false; }
					Step.Op = EOp::KeyDown;
					if (Op == TEXT("tap"))
					{
						Allowed.Add(TEXT("hold_game_seconds"));
						double Hold = 0;
						if (!Number(Json, TEXT("hold_game_seconds"), 0.05, 0.001, 30, Hold)) { Error = TEXT("tap hold_game_seconds must be in [0.001,30]"); return false; }
						Steps.push_back(Step); Steps.push_back({EOp::Wait, "", 0, 0, Hold}); Step.Op = EOp::KeyUp;
					}
					else Down.Add(Key);
				}
			}
		}
		else { Error = TEXT("unknown step op; supported: key_down, key_up, tap, set_axis, mouse_delta, wait, wait_until, face_yaw, move_to"); return false; }
		for (const auto& Field : Json->Values)
		{
			const FString FieldName(*Field.Key); // Shared-string keys in UE 5.8, FString keys in 5.7.
			if (!Allowed.Contains(FieldName)) { Error = TEXT("unknown field in step: ") + FieldName; return false; }
		}
		Steps.push_back(MoveTemp(Step));
	}
	return true;
}

bool Condition(const TSharedPtr<FJsonObject>& Frame, const FStep& Step)
{
	if (!Frame) return false;
	FString Path(UTF8_TO_TCHAR(Step.Path.c_str())); TArray<FString> Parts; Path.ParseIntoArray(Parts, TEXT("/"), false);
	TSharedPtr<FJsonValue> Value = MakeShared<FJsonValueObject>(Frame);
	if (Parts.Num() > 17) return false;
	for (int32 I = 1; I < Parts.Num(); ++I)
	{
		const FString Part = Parts[I].Replace(TEXT("~1"), TEXT("/")).Replace(TEXT("~0"), TEXT("~"));
		if (Value->Type == EJson::Object) Value = Value->AsObject()->TryGetField(Part);
		else if (Value->Type == EJson::Array && !Part.IsEmpty() && Part.IsNumeric())
		{
			const int32 Index = FCString::Atoi(*Part); const auto& Values = Value->AsArray();
			Value = Values.IsValidIndex(Index) ? Values[Index] : nullptr;
		}
		else return false;
		if (!Value) return false;
	}
	if (Step.Comparison == "exists") return Value->Type != EJson::Null;
	if (Step.ValueType == 0) return Value->Type == EJson::Boolean && Value->AsBool() == Step.ExpectedBool;
	if (Step.ValueType == 2) return Value->Type == EJson::String && Value->AsString() == UTF8_TO_TCHAR(Step.ExpectedString.c_str());
	if (Value->Type != EJson::Number || !FMath::IsFinite(Value->AsNumber())) return false;
	const double Number = Value->AsNumber();
	if (Step.Comparison == "eq") return Number == Step.ExpectedNumber;
	if (Step.Comparison == "gt") return Number > Step.ExpectedNumber;
	if (Step.Comparison == "gte") return Number >= Step.ExpectedNumber;
	if (Step.Comparison == "lt") return Number < Step.ExpectedNumber;
	return Number <= Step.ExpectedNumber;
}

class FManager
{
public:
	TMap<FString, FTarget> Targets;
	TMap<FString, TSharedPtr<FSession>> Sessions;
	FDelegateHandle PreTick, PostTick, EndPIE;
	FTSTicker::FDelegateHandle Watchdog;
	FMonolithPIEReflectionProvider ReflectionProvider;

	void Start()
	{
		IModularFeatures::Get().RegisterModularFeature(IMonolithPIEObservationProvider::FeatureName(), &ReflectionProvider);
		PreTick = FWorldDelegates::OnWorldPreActorTick.AddRaw(this, &FManager::BeforeWorld);
		PostTick = FWorldDelegates::OnWorldPostActorTick.AddRaw(this, &FManager::AfterWorld);
		EndPIE = FEditorDelegates::PrePIEEnded.AddLambda([this](bool)
		{
			for (auto& Entry : Sessions) Finish(*Entry.Value, TEXT("cancelled"), TEXT("PIE_ended"));
			Targets.Empty();
		});
		Watchdog = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([this](float)
		{
			for (auto& Entry : Sessions)
			{
				auto& S = *Entry.Value;
				if (!S.Active()) continue;
				if (!S.Primary.Valid()) Finish(S, TEXT("failed"), TEXT("primary_target_expired_or_repossessed"));
				else if (!S.Writer->GetError().IsEmpty()) Finish(S, TEXT("failed"), S.Writer->GetError());
				else if (FPlatformTime::Seconds() - S.OpenWall >= S.WallLimit) Finish(S, TEXT("failed"), TEXT("wall_timeout"));
			}
			return true;
		}), 0.1f);
	}
	~FManager()
	{
		FWorldDelegates::OnWorldPreActorTick.Remove(PreTick);
		FWorldDelegates::OnWorldPostActorTick.Remove(PostTick);
		FEditorDelegates::PrePIEEnded.Remove(EndPIE);
		if (Watchdog.IsValid()) FTSTicker::RemoveTicker(Watchdog);
		for (auto& Entry : Sessions) Finish(*Entry.Value, TEXT("cancelled"), TEXT("module_shutdown"));
		// Writers drain their value-only queues before the DLL is unloaded.
		Sessions.Empty();
		IModularFeatures::Get().UnregisterModularFeature(IMonolithPIEObservationProvider::FeatureName(), &ReflectionProvider);
	}
	bool AnyActive(bool ControlOnly = false) const
	{
		for (const auto& Entry : Sessions) if (Entry.Value->Active() && (!ControlOnly || Entry.Value->Control)) return true;
		return false;
	}
	TSharedPtr<FJsonObject> Describe(FSession& S)
	{
		auto Out = Object();
		Out->SetStringField(TEXT("schema"), TEXT("monolith.pie.session.v1"));
		Out->SetStringField(TEXT("session_id"), S.Id); Out->SetStringField(TEXT("status"), S.State);
		Out->SetStringField(TEXT("stop_reason"), S.Reason); Out->SetStringField(TEXT("mode"), S.Control ? TEXT("control") : TEXT("observe"));
		Out->SetStringField(TEXT("evidence_directory"), S.Directory);
		Out->SetObjectField(TEXT("primary_target"), S.Primary.Identity);
		Out->SetNumberField(TEXT("world_steps"), S.WorldSteps); Out->SetNumberField(TEXT("samples"), S.Samples);
		Out->SetNumberField(TEXT("step_index"), S.Schedule.StepIndex()); Out->SetNumberField(TEXT("latest_sequence"), S.Ring.Latest());
		Out->SetNumberField(TEXT("writer_dropped_records"), S.WriterDropped);
		Out->SetBoolField(TEXT("writer_finished"), S.Writer->IsFinished()); Out->SetStringField(TEXT("writer_error"), S.Writer->GetError());
		Out->SetArrayField(TEXT("cleanup"), S.Cleanup);
		Out->SetStringField(TEXT("business_result"), TEXT("observations_only_not_analyzed"));
		Out->SetStringField(TEXT("input_processing_receipt"), TEXT("not_available"));
		Out->SetStringField(TEXT("PIE_ownership"), TEXT("attached_not_owned"));
		return Out;
	}
	void Record(FSession& S, const TCHAR* Kind, const TSharedPtr<FJsonObject>& Row)
	{
		Row->SetStringField(TEXT("schema"), TEXT("monolith.pie.record.v1"));
		Row->SetStringField(TEXT("session_id"), S.Id); Row->SetStringField(TEXT("kind"), Kind);
		Row->SetNumberField(TEXT("sequence"), S.Ring.Latest() + 1);
		Row->SetStringField(TEXT("engine_frame"), LexToString(GFrameCounter));
		Row->SetNumberField(TEXT("wall_elapsed_seconds"), FPlatformTime::Seconds() - S.OpenWall);
		Row->SetNumberField(TEXT("target_world_steps"), S.WorldSteps);
		const FString Text = Encode(Row);
		if (Text.IsEmpty() || Text.Len() > MaxRowCharacters)
		{
			auto Marker = Object();
			Marker->SetStringField(TEXT("schema"), TEXT("monolith.pie.record.v1"));
			Marker->SetStringField(TEXT("session_id"), S.Id);
			Marker->SetStringField(TEXT("kind"), TEXT("size_limit_marker"));
			Marker->SetNumberField(TEXT("sequence"), S.Ring.Latest() + 1);
			Marker->SetStringField(TEXT("engine_frame"), LexToString(GFrameCounter));
			Marker->SetNumberField(TEXT("wall_elapsed_seconds"), FPlatformTime::Seconds() - S.OpenWall);
			Marker->SetNumberField(TEXT("target_world_steps"), S.WorldSteps);
			Marker->SetStringField(TEXT("attempted_kind"), Kind);
			Marker->SetNumberField(TEXT("measured_tchars"), Text.Len());
			Marker->SetNumberField(TEXT("limit_tchars"), MaxRowCharacters);
			const TArray<TSharedPtr<FJsonValue>>* EndpointsArr = nullptr;
			if (Row->TryGetArrayField(TEXT("endpoints"), EndpointsArr) && EndpointsArr)
			{
				TArray<TSharedPtr<FJsonValue>> Breakdown;
				for (int32 EpIdx = 0; EpIdx < EndpointsArr->Num(); ++EpIdx)
				{
					const auto& EpVal = (*EndpointsArr)[EpIdx];
					if (!EpVal.IsValid() || EpVal->Type != EJson::Object) continue;
					const auto EpObj = EpVal->AsObject();
					auto EpRow = Object();
					EpRow->SetNumberField(TEXT("endpoint_index"), EpIdx);
					EpRow->SetNumberField(TEXT("total_tchars"), Encode(EpObj).Len());
					const TArray<TSharedPtr<FJsonValue>>* ProvsArr = nullptr;
					if (EpObj->TryGetArrayField(TEXT("providers"), ProvsArr) && ProvsArr)
					{
						TArray<TSharedPtr<FJsonValue>> ProvBreakdown;
						for (const auto& PVal : *ProvsArr)
						{
							if (!PVal.IsValid() || PVal->Type != EJson::Object) continue;
							const auto PObj = PVal->AsObject();
							FString PName;
							PObj->TryGetStringField(TEXT("provider"), PName);
							auto PRow = Object();
							PRow->SetStringField(TEXT("provider"), PName);
							PRow->SetNumberField(TEXT("tchars"), Encode(PObj).Len());
							ProvBreakdown.Add(MakeShared<FJsonValueObject>(PRow));
						}
						EpRow->SetArrayField(TEXT("providers"), ProvBreakdown);
					}
					Breakdown.Add(MakeShared<FJsonValueObject>(EpRow));
				}
				Marker->SetArrayField(TEXT("endpoint_tchars"), Breakdown);
			}
			const FString MarkerText = Encode(Marker);
			if (!MarkerText.IsEmpty() && MarkerText.Len() <= MaxRowCharacters)
			{
				S.Ring.Append(Marker);
				S.Writer->Enqueue(TEXT("events.jsonl"), MarkerText + TEXT("\n"), true);
			}
			++S.WriterDropped;
			Finish(S, TEXT("failed"), TEXT("record_serialization_or_size_limit_failure"));
			return;
		}
		S.Ring.Append(Row);
		if (!S.Writer->Enqueue(FCString::Strcmp(Kind, TEXT("frame")) == 0 ? TEXT("frames.jsonl") : TEXT("events.jsonl"), Text + TEXT("\n")))
		{
			++S.WriterDropped;
			Finish(S, TEXT("failed"), TEXT("writer_backpressure_or_failure"));
		}
	}
	bool Send(FSession& S, const FKey& Key, EInputEvent Event, double Value, float Delta, const TCHAR* Phase)
	{
		APlayerController* PC = S.Primary.Controller.Get();
		if (!IsValid(PC) || !S.Primary.World.IsValid() || PC->GetWorld() != S.Primary.World.Get() || S.Primary.World->bIsTearingDown)
			return false;
		const FInputDeviceId Device = IPlatformInputDeviceMapper::Get().GetPrimaryInputDeviceForUser(PC->GetPlatformUserId());
		const double DispatchWorldTime = S.Primary.World->GetTimeSeconds();
#if ENGINE_MINOR_VERSION >= 8
		FInputKeyEventArgs Args = FInputKeyEventArgs::CreateSimulated(Key, Event, static_cast<float>(Value), 1, Device);
		Args.DeltaTime = Delta;
		const bool Handled = PC->InputKey(Args);
#else
		PRAGMA_DISABLE_DEPRECATION_WARNINGS
		FInputKeyParams Args(Key, Event, Value, false, Device);
		Args.DeltaTime = Delta;
		const bool Handled = PC->InputKey(Args);
		PRAGMA_ENABLE_DEPRECATION_WARNINGS
#endif
		auto Row = Object();
		Row->SetStringField(TEXT("key"), Key.ToString()); Row->SetStringField(TEXT("dispatch_phase"), Phase);
		Row->SetNumberField(TEXT("event"), Event); Row->SetNumberField(TEXT("value"), Value);
		Row->SetNumberField(TEXT("world_time"), DispatchWorldTime);
		Row->SetNumberField(TEXT("delta_seconds"), Delta);
		Row->SetBoolField(TEXT("handled_raw"), Handled);
		Row->SetStringField(TEXT("input_contract"), TEXT("controller_key"));
		Record(S, TEXT("input"), Row);
		return true; // The call occurred; handled_raw is deliberately NOT an action-completion result.
	}
	void Finish(FSession& S, const FString& State, const FString& Reason)
	{
		if (!S.Active()) return;
		S.State = State; S.Reason = Reason;
		for (const auto& Key : S.HeldKeys)
		{
			auto Cleanup = Object(); Cleanup->SetStringField(TEXT("key"), Key.ToString());
			Cleanup->SetStringField(TEXT("status"), Send(S, Key, IE_Released, 0, 0, TEXT("cleanup")) ? TEXT("release_submitted_not_consumption_proven") : TEXT("target_unavailable_release_not_submitted"));
			S.Cleanup.Add(MakeShared<FJsonValueObject>(Cleanup));
		}
		for (const auto& Axis : S.Axes)
		{
			auto Cleanup = Object(); Cleanup->SetStringField(TEXT("key"), Axis.Key.ToString());
			Cleanup->SetStringField(TEXT("status"), Send(S, Axis.Key, IE_Axis, 0, 0, TEXT("cleanup")) ? TEXT("zero_submitted_not_consumption_proven") : TEXT("target_unavailable_zero_not_submitted"));
			S.Cleanup.Add(MakeShared<FJsonValueObject>(Cleanup));
		}
		if (S.NavigationMousePending)
		{
			auto Cleanup = Object(); Cleanup->SetStringField(TEXT("key"), EKeys::MouseX.ToString());
			Cleanup->SetStringField(TEXT("status"), Send(S, EKeys::MouseX, IE_Axis, 0, 0, TEXT("cleanup")) ?
				TEXT("zero_submitted_not_consumption_proven") : TEXT("target_unavailable_zero_not_submitted"));
			S.Cleanup.Add(MakeShared<FJsonValueObject>(Cleanup));
		}
		S.HeldKeys.Empty(); S.Axes.Empty();
		S.NavigationKeys.Empty(); S.NavigationMousePending = false;
		Record(S, TEXT("lifecycle"), Describe(S));
		if (!S.Writer->Enqueue(TEXT("summary.json"), Encode(Describe(S)) + TEXT("\n"), true)) ++S.WriterDropped;
		S.Writer->RequestFinish();
	}
	bool SetNavigationKeys(FSession& S, const FNavigationStep& Nav, const std::array<bool, 4>& Directions, float Delta)
	{
		TSet<FKey> Wanted;
		for (int32 Index = 0; Index < 4; ++Index)
		{
			if (Directions[Index]) Wanted.Add(FKey(UTF8_TO_TCHAR(Nav.MoveKeys[Index].c_str())));
		}
		const auto PreviousKeys = S.NavigationKeys;
		for (const FKey& Key : PreviousKeys)
		{
			if (Wanted.Contains(Key)) continue;
			if (!Send(S, Key, IE_Released, 0, Delta, TEXT("native_navigation")) || !S.Active()) return false;
			S.NavigationKeys.Remove(Key); S.HeldKeys.Remove(Key);
		}
		for (const FKey& Key : Wanted)
		{
			if (S.NavigationKeys.Contains(Key)) continue;
			if (S.HeldKeys.Contains(Key) || S.Primary.Controller->IsInputKeyDown(Key))
			{
				Finish(S, TEXT("failed"), TEXT("navigation_key_already_down_outside_step"));
				return false;
			}
			S.NavigationKeys.Add(Key); S.HeldKeys.Add(Key); // Register before input dispatch can fail.
			if (!Send(S, Key, IE_Pressed, 1, Delta, TEXT("native_navigation")) || !S.Active()) return false;
		}
		return true;
	}
	bool SetNavigationMouse(FSession& S, double Mouse, float Delta)
	{
		if (!S.NavigationMousePending && Mouse == 0) return true;
		S.NavigationMousePending = true; // Finish must also zero a pulse if its evidence cannot be queued.
		if (!Send(S, EKeys::MouseX, IE_Axis, Mouse, Delta, TEXT("native_navigation")) || !S.Active()) return false;
		S.NavigationMousePending = Mouse != 0;
		return true;
	}
	bool TickNavigation(FSession& S, const FStep& Step, double Now, float Delta)
	{
		if (!S.Primary.LocalInput())
		{ Finish(S, TEXT("failed"), TEXT("navigation_local_input_unavailable")); return false; }
		const FNavigationStep& Nav = Step.Navigation;
		const double Yaw = S.Primary.Controller->GetControlRotation().Yaw;
		const bool Move = Step.Op == EOp::MoveTo;
		const FVector Location = S.Primary.Pawn->GetActorLocation();
		const double DX = Nav.X - Location.X, DY = Nav.Y - Location.Y;
		const double Distance = Move ? std::hypot(DX, DY) : 0;
		if (!FMath::IsFinite(Yaw) || !FMath::IsFinite(Distance))
		{ Finish(S, TEXT("failed"), TEXT("navigation_non_finite_geometry")); return false; }
		if (!S.NavigationStart)
		{
			S.NavigationStart = Now;
			S.NavigationPreviousYaw = Yaw;
		}
		if (NavigationExpired(Now, *S.NavigationStart, Step.Seconds))
		{
			Finish(S, TEXT("failed"), Move ? TEXT("move_to_game_timeout") : TEXT("face_yaw_game_timeout"));
			return false;
		}
		const double YawDelta = FMath::FindDeltaAngleDegrees(S.NavigationPreviousYaw, Yaw);
		S.NavigationPreviousYaw = Yaw;
		if (Move && !S.Navigation.ArrivalDistance && Distance <= Nav.ToleranceCm)
		{
			S.Navigation.ArrivalDistance = Distance;
		}
		std::array<bool, 4> Directions{};
		double Mouse = 0;
		bool Done = false;
		if (Move && !S.Navigation.ArrivalDistance)
		{
			const double Heading = FMath::RadiansToDegrees(FMath::Atan2(DY, DX));
			const double Error = FMath::FindDeltaAngleDegrees(Yaw, Heading);
			Directions = DirectionKeys(Error, Nav.Strafe);
			if (!Nav.Strafe) Mouse = S.Navigation.Mouse(Error, YawDelta, 2, Nav);
		}
		else if (!Move || Nav.FinalYaw)
		{
			const double GoalYaw = FMath::Fmod(Move ? *Nav.FinalYaw : Nav.Yaw, 360.0);
			const double Error = FMath::FindDeltaAngleDegrees(Yaw, GoalYaw);
			Done = S.Navigation.Settled(FMath::Abs(Error) <= Nav.YawTolerance);
			Mouse = S.Navigation.Mouse(Error, YawDelta, Nav.YawTolerance, Nav);
		}
		else Done = true;
		if (!SetNavigationKeys(S, Nav, Directions, Delta) || !SetNavigationMouse(S, Mouse, Delta))
		{
			Finish(S, TEXT("failed"), TEXT("navigation_input_dispatch_failed"));
			return false;
		}
		if (Done)
		{
			auto Row = Object();
			Row->SetStringField(TEXT("op"), Move ? TEXT("move_to") : TEXT("face_yaw"));
			Row->SetStringField(TEXT("status"), TEXT("within_tolerance"));
			Row->SetNumberField(TEXT("controller_yaw"), Yaw);
			Row->SetNumberField(TEXT("elapsed_game_seconds"), Now - *S.NavigationStart);
			if (Move)
			{
				Row->SetNumberField(TEXT("arrival_distance_xy_cm"), *S.Navigation.ArrivalDistance);
				Row->SetNumberField(TEXT("final_distance_xy_cm"), Distance);
				Row->SetObjectField(TEXT("pawn_location"), Vector(Location));
				if (Nav.Z) Row->SetNumberField(TEXT("target_z_report_only"), *Nav.Z);
			}
			Record(S, TEXT("navigation"), Row);
			S.NavigationStart.reset();
			S.Navigation = {};
		}
		return Done;
	}
	TSharedPtr<FJsonObject> Snapshot(const FTarget& T, const FSession& S)
	{
		auto Out = Object(); Out->SetObjectField(TEXT("identity"), T.Identity);
		if (!T.Valid()) { Out->SetStringField(TEXT("status"), TEXT("target_unavailable")); return Out; }
		UWorld* World = T.World.Get(); APawn* Pawn = T.Pawn.Get();
		Out->SetStringField(TEXT("status"), TEXT("available"));
		Out->SetNumberField(TEXT("world_time"), World->GetTimeSeconds());
		Out->SetNumberField(TEXT("local_role"), Pawn->GetLocalRole());
		Out->SetBoolField(TEXT("locally_controlled"), Pawn->IsLocallyControlled());
		Out->SetStringField(TEXT("read_phase"), World == S.Primary.World.Get() ? TEXT("world_post_actor_tick") : TEXT("other_world_latest_read_not_atomic"));
		Out->SetObjectField(TEXT("location"), Vector(Pawn->GetActorLocation()));
		Out->SetObjectField(TEXT("velocity"), Vector(Pawn->GetVelocity()));
		Out->SetObjectField(TEXT("rotation_degrees"), Vector(Pawn->GetActorRotation().Euler()));
		if (const ACharacter* Character = Cast<ACharacter>(Pawn))
		{
			if (const UCharacterMovementComponent* Movement = Character->GetCharacterMovement())
			{
				auto CMC = Object(); CMC->SetNumberField(TEXT("movement_mode"), Movement->MovementMode);
				CMC->SetNumberField(TEXT("custom_movement_mode"), Movement->CustomMovementMode);
				CMC->SetBoolField(TEXT("falling"), Movement->IsFalling()); CMC->SetBoolField(TEXT("moving_on_ground"), Movement->IsMovingOnGround());
				CMC->SetObjectField(TEXT("acceleration"), Vector(Movement->GetCurrentAcceleration()));
				CMC->SetObjectField(TEXT("velocity"), Vector(Movement->Velocity)); Out->SetObjectField(TEXT("character_movement"), CMC);
			}
		}
		auto Animation = Object(); Animation->SetStringField(TEXT("status"), TEXT("metadata_only"));
		TArray<USkeletalMeshComponent*> Meshes; Pawn->GetComponents(Meshes);
		TArray<TSharedPtr<FJsonValue>> MeshRows;
		for (const auto* Mesh : Meshes)
		{
			if (MeshRows.Num() >= 16) { Animation->SetBoolField(TEXT("truncated"), true); break; }
			auto Row = Object(); Row->SetStringField(TEXT("component_path"), Mesh->GetPathName());
			Row->SetBoolField(TEXT("registered"), Mesh->IsRegistered());
			const auto* Anim = Mesh->GetAnimInstance();
			Row->SetStringField(TEXT("anim_instance_path"), Anim ? Anim->GetPathName() : TEXT(""));
			Row->SetStringField(TEXT("anim_class_path"), Anim ? Anim->GetClass()->GetPathName() : TEXT(""));
			MeshRows.Add(MakeShared<FJsonValueObject>(Row));
		}
		Animation->SetArrayField(TEXT("meshes"), MeshRows); Out->SetObjectField(TEXT("animation"), Animation);
		TArray<TSharedPtr<FJsonValue>> ProviderRows;
		const auto Providers = IModularFeatures::Get().GetModularFeatureImplementations<IMonolithPIEObservationProvider>(IMonolithPIEObservationProvider::FeatureName());
		for (const auto& Name : S.Providers)
		{
			auto Row = Object(); Row->SetStringField(TEXT("provider"), Name);
			TArray<IMonolithPIEObservationProvider*> Matches;
			for (auto* Provider : Providers) if (Provider && Provider->GetProviderName().ToString() == Name) Matches.Add(Provider);
			if (Matches.Num() != 1) Row->SetStringField(TEXT("status"), Matches.IsEmpty() ? TEXT("not_available") : TEXT("ambiguous_provider"));
			else
			{
				FMonolithPIEObservationContext Context{World, T.Controller.Get(), Pawn, GFrameCounter, World->GetTimeSeconds(), Out->GetStringField(TEXT("read_phase"))};
				const TSharedPtr<FJsonObject>* Options = nullptr;
				if (S.ProviderOptions->TryGetObjectField(Name, Options)) Context.Options = *Options;
				else Context.Options = Object();
				const double Started = FPlatformTime::Seconds();
				const auto Data = Matches[0]->Observe(Context);
				Row->SetNumberField(TEXT("sampling_duration_ms"), (FPlatformTime::Seconds() - Started) * 1000.0);
				Row->SetStringField(TEXT("schema"), Matches[0]->GetSchemaVersion());
				Row->SetStringField(TEXT("status"), Data.IsValid() ? TEXT("provider_result") : TEXT("not_available"));
				if (Data.IsValid()) Row->SetObjectField(TEXT("data"), Data);
			}
			ProviderRows.Add(MakeShared<FJsonValueObject>(Row));
		}
		Out->SetArrayField(TEXT("providers"), ProviderRows);
		return Out;
	}
	void BeforeWorld(UWorld* World, ELevelTick TickType, float Delta)
	{
		if (!World || TickType == LEVELTICK_TimeOnly || World->IsPaused() || Delta <= 0) return;
		for (auto& Entry : Sessions)
		{
			auto& S = *Entry.Value;
			if (!S.Active() || S.Primary.World.Get() != World) continue;
			if (!S.Primary.Valid()) { Finish(S, TEXT("failed"), TEXT("primary_target_expired_or_repossessed")); continue; }
			const double Now = World->GetTimeSeconds();
			if (Now < S.LastWorldTime) { Finish(S, TEXT("failed"), TEXT("world_clock_regressed")); continue; }
			if (Now <= S.LastWorldTime) continue;
			S.LastWorldTime = Now; ++S.WorldSteps;
			if (!S.Control || S.State != TEXT("running")) continue;
			const FStep* Current = S.Schedule.Current();
			const bool Met = Current && (IsNavigation(Current->Op) ? TickNavigation(S, *Current, Now, Delta) :
				Current->Op == EOp::WaitUntil && Condition(S.LastFrame, *Current));
			if (!S.Active()) continue;
			const auto Step = S.Schedule.Advance(Now, Met);
			if (S.Schedule.FailedCondition()) { Finish(S, TEXT("failed"), TEXT("wait_until_game_timeout")); continue; }
			if (Step)
			{
				const FKey Key(UTF8_TO_TCHAR(Step->Key.c_str()));
				if (Step->Op == EOp::KeyDown)
				{
					if (S.Primary.Controller->IsInputKeyDown(Key)) { Finish(S, TEXT("failed"), TEXT("key_already_down_outside_this_session")); continue; }
					S.HeldKeys.Add(Key); // Register intent BEFORE dispatch.
					Send(S, Key, IE_Pressed, 1, Delta, TEXT("world_pre_actor_tick"));
				}
				else if (Step->Op == EOp::KeyUp)
				{
					Send(S, Key, IE_Released, 0, Delta, TEXT("world_pre_actor_tick")); S.HeldKeys.Remove(Key);
				}
				else if (Step->Op == EOp::Axis) S.Axes.Add(Key, Step->Value);
				else if (Step->Op == EOp::MouseDelta)
				{
					Send(S, EKeys::MouseX, IE_Axis, Step->Value, Delta, TEXT("world_pre_actor_tick"));
					Send(S, EKeys::MouseY, IE_Axis, Step->Y, Delta, TEXT("world_pre_actor_tick"));
				}
				else if (Step->Op == EOp::WaitUntil)
				{
					auto Receipt = Object(); Receipt->SetStringField(TEXT("path"), UTF8_TO_TCHAR(Step->Path.c_str()));
					Receipt->SetStringField(TEXT("status"), TEXT("satisfied_by_last_sample"));
					Receipt->SetNumberField(TEXT("source_sequence"), S.LastFrame->GetNumberField(TEXT("sequence")));
					Record(S, TEXT("condition"), Receipt);
				}
			}
			if (!S.Active()) continue;
			const auto AxesThisTick = S.Axes;
			for (const auto& Axis : AxesThisTick)
			{
				Send(S, Axis.Key, IE_Axis, Axis.Value, Delta, TEXT("world_pre_actor_tick"));
				if (!S.Active()) break;
				if (Axis.Value == 0) S.Axes.Remove(Axis.Key);
			}
			S.CompleteAfterPost = S.Schedule.Complete();
		}
	}
	void AfterWorld(UWorld* World, ELevelTick TickType, float Delta)
	{
		if (!World || TickType == LEVELTICK_TimeOnly || World->IsPaused() || Delta <= 0) return;
		for (auto& Entry : Sessions)
		{
			auto& S = *Entry.Value;
			if (!S.Active() || S.Primary.World.Get() != World || !S.Primary.Valid()) continue;
			const double Now = World->GetTimeSeconds();
			if (Now <= S.LastPostTime) continue;
			S.LastPostTime = Now;
			if (S.LastSampleTime < 0 || Now - S.LastSampleTime >= S.SampleInterval || S.CompleteAfterPost)
			{
				auto Row = Object(); TArray<TSharedPtr<FJsonValue>> Endpoints;
				const double Started = FPlatformTime::Seconds();
				Endpoints.Add(MakeShared<FJsonValueObject>(Snapshot(S.Primary, S)));
				for (const auto& Target : S.Observers) Endpoints.Add(MakeShared<FJsonValueObject>(Snapshot(Target, S)));
				Row->SetArrayField(TEXT("endpoints"), Endpoints);
				Row->SetNumberField(TEXT("sampling_duration_ms"), (FPlatformTime::Seconds() - Started) * 1000.0);
				Row->SetStringField(TEXT("cross_endpoint_pairing"), TEXT("explicit_selection_not_transport_verified"));
				if (S.Control)
				{
					auto Keys = Object(); for (const auto& Key : S.HeldKeys) Keys->SetBoolField(Key.ToString(), S.Primary.Controller->IsInputKeyDown(Key));
					Row->SetObjectField(TEXT("owned_key_states"), Keys);
				}
				Record(S, TEXT("frame"), Row); S.LastFrame = Row; S.LastSampleTime = Now; ++S.Samples;
				if (S.Active())
				{
					bool bAllBindingsHealthy = true;
					TArray<TSharedPtr<FJsonValue>> UnhealthyProviders;
					for (int32 EpIdx = 0; EpIdx < Endpoints.Num(); ++EpIdx)
					{
						const auto& EpVal = Endpoints[EpIdx];
						if (!EpVal.IsValid() || EpVal->Type != EJson::Object) continue;
						const TArray<TSharedPtr<FJsonValue>>* ProvsArr = nullptr;
						if (!EpVal->AsObject()->TryGetArrayField(TEXT("providers"), ProvsArr) || !ProvsArr) continue;
						for (const auto& PVal : *ProvsArr)
						{
							if (!PVal.IsValid() || PVal->Type != EJson::Object) continue;
							const auto PObj = PVal->AsObject();
							const TSharedPtr<FJsonObject>* DataObj = nullptr;
							if (!PObj->TryGetObjectField(TEXT("data"), DataObj) || !DataObj || !DataObj->IsValid()) continue;
							bool bProviderHealthy = true;
							if ((*DataObj)->TryGetBoolField(TEXT("binding_healthy"), bProviderHealthy) && !bProviderHealthy)
							{
								bAllBindingsHealthy = false;
								auto URow = Object();
								URow->SetNumberField(TEXT("endpoint_index"), EpIdx);
								FString PName, PStatus;
								PObj->TryGetStringField(TEXT("provider"), PName);
								(*DataObj)->TryGetStringField(TEXT("status"), PStatus);
								URow->SetStringField(TEXT("provider"), PName);
								URow->SetStringField(TEXT("status"), PStatus);
								double StaleCount = 0;
								if ((*DataObj)->TryGetNumberField(TEXT("stale_count"), StaleCount)) URow->SetNumberField(TEXT("stale_count"), StaleCount);
								UnhealthyProviders.Add(MakeShared<FJsonValueObject>(URow));
							}
						}
					}
					if (!bAllBindingsHealthy && S.LastBindingHealthy)
					{
						auto Boundary = Object();
						Boundary->SetStringField(TEXT("event"), TEXT("provider_binding_unhealthy"));
						Boundary->SetNumberField(TEXT("frame_sequence"), Row->GetNumberField(TEXT("sequence")));
						Boundary->SetArrayField(TEXT("unhealthy_providers"), UnhealthyProviders);
						Record(S, TEXT("boundary"), Boundary);
					}
					S.LastBindingHealthy = bAllBindingsHealthy;
				}
			}
			if (S.Samples >= 10000) Finish(S, TEXT("failed"), TEXT("sample_limit_reached"));
			else if (S.CompleteAfterPost) Finish(S, TEXT("complete"), TEXT("steps_dispatched_final_post_actor_sample_taken"));
			else if (!S.Control && Now - S.GameStart >= S.ObserveDuration) Finish(S, TEXT("complete"), TEXT("observation_duration_elapsed"));
		}
	}
};

TUniquePtr<FManager> GPIEManager;

TSharedPtr<FSession> Session(const TSharedPtr<FJsonObject>& Params, bool RequireToken)
{
	FString Id, Token;
	if (!GPIEManager || !String(Params, TEXT("session_id"), Id)) return {};
	const auto* Found = GPIEManager->Sessions.Find(Id);
	if (!Found || (RequireToken && (!String(Params, TEXT("control_token"), Token) || Token != (*Found)->Token))) return {};
	return *Found;
}
bool CanCall() { return IsInGameThread() && GPIEManager != nullptr; }
}

bool FMonolithPIEService::HasActiveSessions() { return IsInGameThread() && GPIEManager && GPIEManager->AnyActive(); }
bool FMonolithPIEService::HasActiveInputLease() { return IsInGameThread() && GPIEManager && GPIEManager->AnyActive(true); }
void FMonolithPIEService::RegisterExternalActivity(FName Name, TFunction<bool()> IsBusy)
{
	check(IsInGameThread()); ExternalActivity.Add(Name, MoveTemp(IsBusy));
}
void FMonolithPIEService::UnregisterExternalActivity(FName Name) { check(IsInGameThread()); ExternalActivity.Remove(Name); }

FMonolithActionResult FMonolithPIEActions::Capabilities(const TSharedPtr<FJsonObject>&)
{
	if (!CanCall()) return FMonolithActionResult::Error(TEXT("PIE service requires its loaded editor module and game thread"));
	auto Out = Object(); Out->SetStringField(TEXT("schema"), TEXT("monolith.pie.capabilities.v1"));
	Out->SetStringField(TEXT("scenario_schema"), ScenarioSchema);
	Out->SetNumberField(TEXT("process_id"), FPlatformProcess::GetCurrentProcessId());
	Out->SetStringField(TEXT("engine_version"), FEngineVersion::Current().ToString());
	Out->SetStringField(TEXT("implementation_version"), ImplementationVersion);
	Out->SetStringField(TEXT("project_file"), FPaths::ConvertRelativePathToFull(FPaths::GetProjectFilePath()));
	Out->SetStringField(TEXT("module_file"), FModuleManager::Get().GetModuleFilename(TEXT("MonolithPIE")));
	Out->SetArrayField(TEXT("available"), Strings({TEXT("attached_PIE_sessions"), TEXT("controller_key"), TEXT("semantic_key_bindings"), TEXT("observation_condition_waits"), TEXT("provider_options"), TEXT("mouse_delta"), TEXT("axis_1d"), TEXT("actor_movement"), TEXT("animation_identity_only"), TEXT("explicit_same_process_observation_targets"), TEXT("modular_observation_providers"), TEXT("bounded_cursor_ring"), TEXT("async_JSONL_writer"), TEXT("record_size_limit_marker"), TEXT("provider_stale_boundary_events"), TEXT("native_face_yaw"), TEXT("native_move_to"), TEXT("client_capture_viewport_guard")}));
	Out->SetBoolField(TEXT("input_lease_active"), GPIEManager->AnyActive(true));
	Out->SetArrayField(TEXT("not_available"), Strings({TEXT("managed_action_injection"), TEXT("automatic_authority_pairing"), TEXT("SavedMove_receipts"), TEXT("full_animation_graph"), TEXT("input_processing_receipts"), TEXT("PIE_start_stop_ownership"), TEXT("separate_process_observation")}));
	TArray<TSharedPtr<FJsonValue>> Names;
	for (auto* Provider : IModularFeatures::Get().GetModularFeatureImplementations<IMonolithPIEObservationProvider>(IMonolithPIEObservationProvider::FeatureName()))
	{
		if (Names.Num() >= 64) break;
		auto Row = Object(); Row->SetStringField(TEXT("name"), Provider->GetProviderName().ToString()); Row->SetStringField(TEXT("schema"), Provider->GetSchemaVersion());
		Names.Add(MakeShared<FJsonValueObject>(Row));
	}
	Out->SetArrayField(TEXT("providers"), Names);
	return FMonolithActionResult::Success(Out);
}

FMonolithActionResult FMonolithPIEActions::ListTargets(const TSharedPtr<FJsonObject>&)
{
	if (!CanCall()) return FMonolithActionResult::Error(TEXT("game_thread_required"));
	for (auto It = GPIEManager->Targets.CreateIterator(); It; ++It) if (!It.Value().Valid()) It.RemoveCurrent();
	TArray<TSharedPtr<FJsonValue>> Rows;
	bool Truncated = false;
	// AutomationLibrary.take_high_res_screenshot uses this Level Editor viewport.
	// Report the exact match so an external camera tool can refuse another world's render surface.
	auto* LevelEditor = FModuleManager::GetModulePtr<FLevelEditorModule>(TEXT("LevelEditor"));
	const auto LevelViewport = LevelEditor ? LevelEditor->GetFirstActiveLevelViewport() : nullptr;
	const FViewport* ScreenshotViewport = LevelViewport ? LevelViewport->GetActiveViewport() : nullptr;
	if (GEngine) for (const FWorldContext& Context : GEngine->GetWorldContexts())
	{
		UWorld* World = Context.World();
		if (Context.WorldType != EWorldType::PIE || !IsValid(World) || World->bIsTearingDown) continue;
		for (auto It = World->GetPlayerControllerIterator(); It; ++It)
		{
			APlayerController* PC = It->Get(); APawn* Pawn = IsValid(PC) ? PC->GetPawn() : nullptr;
			if (!IsValid(Pawn)) continue;
			FTarget* Target = nullptr;
			for (auto& Entry : GPIEManager->Targets)
				if (Entry.Value.World.Get() == World && Entry.Value.Controller.Get() == PC && Entry.Value.Pawn.Get() == Pawn) { Target = &Entry.Value; break; }
			if (!Target)
			{
				if (GPIEManager->Targets.Num() >= MaxTargets) { Truncated = true; continue; }
				FTarget New; New.Id = FGuid::NewGuid().ToString(EGuidFormats::Digits); New.World = World; New.Controller = PC; New.Pawn = Pawn;
				const FString NewId = New.Id;
				Target = &GPIEManager->Targets.Add(NewId, MoveTemp(New));
			}
			auto Row = Object(); Row->SetStringField(TEXT("target_id"), Target->Id);
			Row->SetStringField(TEXT("world_path"), World->GetPathName()); Row->SetStringField(TEXT("controller_path"), PC->GetPathName());
			Row->SetStringField(TEXT("pawn_path"), Pawn->GetPathName()); Row->SetStringField(TEXT("pawn_class"), Pawn->GetClass()->GetPathName());
			Row->SetNumberField(TEXT("process_id"), FPlatformProcess::GetCurrentProcessId()); Row->SetNumberField(TEXT("PIE_instance"), Context.PIEInstance);
			Row->SetNumberField(TEXT("net_mode"), World->GetNetMode()); Row->SetNumberField(TEXT("local_role"), Pawn->GetLocalRole());
			Row->SetBoolField(TEXT("locally_controlled"), Pawn->IsLocallyControlled()); Row->SetBoolField(TEXT("local_input_eligible"), Target->LocalInput());
			const UGameViewportClient* GameViewport = World->GetGameViewport();
			const UGameInstance* GameInstance = World->GetGameInstance();
			Row->SetBoolField(TEXT("client_capture_viewport_matches"), World->GetNetMode() == NM_Client &&
				ScreenshotViewport && GameViewport && ScreenshotViewport == GameViewport->Viewport &&
				GameInstance && GameInstance->GetLocalPlayers().Num() == 1);
			const auto* PS = PC->GetPlayerState<APlayerState>();
			if (PS) { Row->SetNumberField(TEXT("player_id"), PS->GetPlayerId()); Row->SetStringField(TEXT("player_state_path"), PS->GetPathName()); }
			Row->SetStringField(TEXT("pairing_status"), TEXT("not_automatically_paired"));
			Target->Identity = Row; Rows.Add(MakeShared<FJsonValueObject>(Row));
		}
	}
	auto Out = Object(); Out->SetStringField(TEXT("schema"), TEXT("monolith.pie.targets.v1"));
	Out->SetArrayField(TEXT("targets"), Rows); Out->SetBoolField(TEXT("truncated"), Truncated);
	return FMonolithActionResult::Success(Out);
}

FMonolithActionResult FMonolithPIEActions::Open(const TSharedPtr<FJsonObject>& Params)
{
	if (!Params.IsValid()) return Invalid(TEXT("params required"));
	FString TargetId, Mode = TEXT("observe"); TArray<FString> ObserverIds, Providers;
	double WallLimit, Interval, Duration;
	if (!String(Params, TEXT("target_id"), TargetId) || (Params->HasField(TEXT("mode")) && !String(Params, TEXT("mode"), Mode)) ||
		(Mode != TEXT("observe") && Mode != TEXT("control")) ||
		!StringArray(Params, TEXT("observation_target_ids"), MaxObservers, ObserverIds) || !StringArray(Params, TEXT("providers"), 8, Providers) ||
		!Number(Params, TEXT("wall_timeout_seconds"), 60, 1, 600, WallLimit) || !Number(Params, TEXT("sample_interval_seconds"), 1.0/30.0, 0, 10, Interval) ||
		!Number(Params, TEXT("observe_game_seconds"), 5, 0.001, 120, Duration))
		return Invalid(TEXT("invalid target/mode/observer/provider list or timing bounds"));
	if (!CanCall()) return FMonolithActionResult::Error(TEXT("game_thread_required"));
	TSharedPtr<FJsonObject> ProviderOptions = Object();
	if (Params->HasField(TEXT("provider_options")))
	{
		const TSharedPtr<FJsonObject>* Options = nullptr;
		if (!Params->TryGetObjectField(TEXT("provider_options"), Options) || Encode(*Options).Len() > 16384) return Invalid(TEXT("provider_options must be a bounded object"));
		ProviderOptions = *Options;
		for (const auto& Entry : ProviderOptions->Values)
			if (!Providers.Contains(FString(*Entry.Key)) || Entry.Value->Type != EJson::Object) return Invalid(TEXT("provider_options names must be requested providers and values must be objects"));
	}
	const auto Registered = IModularFeatures::Get().GetModularFeatureImplementations<IMonolithPIEObservationProvider>(IMonolithPIEObservationProvider::FeatureName());
	for (const auto& Name : Providers)
	{
		TArray<IMonolithPIEObservationProvider*> Matches;
		for (auto* Provider : Registered) if (Provider->GetProviderName().ToString() == Name) Matches.Add(Provider);
		if (Matches.Num() != 1) return Invalid(TEXT("requested provider missing or ambiguous: ") + Name);
		const TSharedPtr<FJsonObject>* Options = nullptr; FString Error;
		if (!Matches[0]->ValidateOptions(ProviderOptions->TryGetObjectField(Name, Options) ? *Options : Object(), Error)) return Invalid(Name + TEXT(": ") + Error);
	}
	if (GPIEManager->Sessions.Num() >= MaxSessions) return FMonolithActionResult::Error(TEXT("retained_session_limit; close finished sessions"));
	int32 Active = 0;
	for (const auto& Entry : GPIEManager->Sessions) if (Entry.Value->Active()) ++Active;
	if (Active >= MaxActiveSessions) return FMonolithActionResult::Error(TEXT("active_session_limit"));
	const auto* Target = GPIEManager->Targets.Find(TargetId);
	if (!Target || !Target->Valid()) return Invalid(TEXT("target_id expired or unknown; discover targets again"));
	if (Mode == TEXT("control") && !Target->LocalInput()) return Invalid(TEXT("control requires an actual local PlayerController with PlayerInput"));
	for (const auto& Entry : ExternalActivity) if (Entry.Value()) return FMonolithActionResult::Error(TEXT("legacy_PIE_activity_busy: ") + Entry.Key.ToString());
	for (const auto& Entry : GPIEManager->Sessions)
		if (Entry.Value->Active() && Entry.Value->Control && Mode == TEXT("control") && Entry.Value->Primary.Controller == Target->Controller)
			return FMonolithActionResult::Error(TEXT("controller_input_lease_busy"));
	auto S = MakeShared<FSession>(); S->Id = FGuid::NewGuid().ToString(EGuidFormats::Digits); S->Token = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	S->Primary = *Target; S->Control = Mode == TEXT("control"); S->Providers = Providers; S->ProviderOptions = ProviderOptions;
	for (const auto& Id : ObserverIds)
	{
		const auto* Other = GPIEManager->Targets.Find(Id);
		if (!Other || !Other->Valid() || Id == TargetId) return Invalid(TEXT("observation target missing, expired, or repeats primary"));
		S->Observers.Add(*Other);
	}
	S->OpenWall = FPlatformTime::Seconds(); S->WallLimit = WallLimit; S->SampleInterval = Interval; S->ObserveDuration = Duration;
	S->GameStart = S->LastWorldTime = Target->World->GetTimeSeconds();
	S->Directory = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Monolith/PIE"), S->Id));
	if (!IFileManager::Get().MakeDirectory(*S->Directory, true)) return FMonolithActionResult::Error(TEXT("evidence_directory_creation_failed"));
	S->Writer = MakeUnique<FMonolithPIEWriter>(S->Directory);
	if (!S->Writer->Start()) return FMonolithActionResult::Error(TEXT("writer_thread_creation_failed"));
	if (!S->Control) S->State = TEXT("running");
	GPIEManager->Sessions.Add(S->Id, S);
	auto Manifest = GPIEManager->Describe(*S); Manifest->SetStringField(TEXT("engine_version"), FEngineVersion::Current().ToString());
	Manifest->SetStringField(TEXT("project_file"), FPaths::ConvertRelativePathToFull(FPaths::GetProjectFilePath()));
	Manifest->SetStringField(TEXT("implementation_version"), ImplementationVersion);
	Manifest->SetStringField(TEXT("module_file"), FModuleManager::Get().GetModuleFilename(TEXT("MonolithPIE")));
	Manifest->SetNumberField(TEXT("sample_interval_seconds"), S->SampleInterval);
	Manifest->SetNumberField(TEXT("wall_timeout_seconds"), S->WallLimit);
	Manifest->SetNumberField(TEXT("observe_game_seconds"), S->ObserveDuration);
	Manifest->SetStringField(TEXT("input_contract"), S->Control ? TEXT("controller_key") : TEXT("none"));
	TArray<TSharedPtr<FJsonValue>> ManifestTargets;
	ManifestTargets.Add(MakeShared<FJsonValueObject>(S->Primary.Identity));
	for (const auto& Observer : S->Observers) ManifestTargets.Add(MakeShared<FJsonValueObject>(Observer.Identity));
	Manifest->SetArrayField(TEXT("observation_targets"), ManifestTargets);
	TArray<TSharedPtr<FJsonValue>> ManifestProviders;
	for (const auto& Provider : S->Providers) ManifestProviders.Add(MakeShared<FJsonValueString>(Provider));
	Manifest->SetArrayField(TEXT("providers"), ManifestProviders);
	Manifest->SetObjectField(TEXT("provider_options"), S->ProviderOptions);
	if (!S->Writer->Enqueue(TEXT("manifest.json"), Encode(Manifest) + TEXT("\n")))
		GPIEManager->Finish(*S, TEXT("failed"), TEXT("manifest_enqueue_failed"));
	GPIEManager->Record(*S, TEXT("lifecycle"), GPIEManager->Describe(*S));
	auto Out = GPIEManager->Describe(*S); Out->SetStringField(TEXT("control_token"), S->Token);
	return FMonolithActionResult::Success(Out);
}

FMonolithActionResult FMonolithPIEActions::Run(const TSharedPtr<FJsonObject>& Params)
{
	if (!Params.IsValid()) return Invalid(TEXT("params required"));
	std::vector<FStep> Steps; FString Error;
	if (!ParseSteps(Params, Steps, Error)) return Invalid(Error); // Validate entire plan before touching a live object.
	if (!CanCall()) return FMonolithActionResult::Error(TEXT("game_thread_required"));
	const auto S = Session(Params, true);
	if (!S) return Invalid(TEXT("unknown session or invalid control_token"));
	if (!S->Control || S->State != TEXT("ready")) return Invalid(TEXT("run_steps requires a ready control session; one plan per session"));
	if (!S->Primary.LocalInput()) return Invalid(TEXT("local input target expired"));
	S->Schedule.Start(MoveTemp(Steps)); S->State = TEXT("running");
	auto Plan = Object();
	Plan->SetStringField(TEXT("scenario_schema"), ScenarioSchema);
	const TArray<TSharedPtr<FJsonValue>>* AuthoredSteps = nullptr;
	Params->TryGetArrayField(TEXT("steps"), AuthoredSteps);
	Plan->SetArrayField(TEXT("steps"), *AuthoredSteps);
	const TSharedPtr<FJsonObject>* Bindings = nullptr;
	if (Params->TryGetObjectField(TEXT("bindings"), Bindings)) Plan->SetObjectField(TEXT("bindings"), *Bindings);
	GPIEManager->Record(*S, TEXT("plan"), Plan);
	return FMonolithActionResult::Success(GPIEManager->Describe(*S));
}

FMonolithActionResult FMonolithPIEActions::Poll(const TSharedPtr<FJsonObject>& Params)
{
	if (!Params.IsValid()) return Invalid(TEXT("params required"));
	double Cursor, Limit;
	if (!Number(Params, TEXT("after_sequence"), 0, 0, 9007199254740991.0, Cursor) || FMath::FloorToDouble(Cursor) != Cursor ||
		!Number(Params, TEXT("limit"), 16, 1, 32, Limit) || FMath::FloorToDouble(Limit) != Limit) return Invalid(TEXT("cursor and limit must be bounded nonnegative integers"));
	if (!CanCall()) return FMonolithActionResult::Error(TEXT("game_thread_required"));
	const auto S = Session(Params, false); if (!S) return Invalid(TEXT("unknown session_id"));
	const auto Page = S->Ring.Read(static_cast<uint64>(Cursor), static_cast<size_t>(Limit));
	if (Page.InvalidCursor) return Invalid(TEXT("after_sequence is ahead of this session"));
	auto Out = GPIEManager->Describe(*S); TArray<TSharedPtr<FJsonValue>> Rows;
	for (const auto& Row : Page.Records) Rows.Add(MakeShared<FJsonValueObject>(Row.Value));
	Out->SetArrayField(TEXT("records"), Rows); Out->SetNumberField(TEXT("next_sequence"), Page.Cursor);
	Out->SetNumberField(TEXT("oldest_available_sequence"), Page.Oldest); Out->SetBoolField(TEXT("ring_gap"), Page.Gap); Out->SetBoolField(TEXT("has_more"), Page.More);
	return FMonolithActionResult::Success(Out);
}

FMonolithActionResult FMonolithPIEActions::Cancel(const TSharedPtr<FJsonObject>& Params)
{
	if (!CanCall()) return FMonolithActionResult::Error(TEXT("game_thread_required"));
	const auto S = Session(Params, true); if (!S) return Invalid(TEXT("unknown session or invalid control_token"));
	GPIEManager->Finish(*S, TEXT("cancelled"), TEXT("owner_cancelled"));
	return FMonolithActionResult::Success(GPIEManager->Describe(*S));
}

FMonolithActionResult FMonolithPIEActions::Close(const TSharedPtr<FJsonObject>& Params)
{
	if (!CanCall()) return FMonolithActionResult::Error(TEXT("game_thread_required"));
	const auto S = Session(Params, true); if (!S) return Invalid(TEXT("unknown session or invalid control_token"));
	GPIEManager->Finish(*S, TEXT("cancelled"), TEXT("owner_closed"));
	auto Out = GPIEManager->Describe(*S); const bool Closed = S->Writer->IsFinished(); Out->SetBoolField(TEXT("closed"), Closed);
	if (Closed) GPIEManager->Sessions.Remove(S->Id);
	return FMonolithActionResult::Success(Out);
}

void FMonolithPIEActions::Startup()
{
	GPIEManager = MakeUnique<FManager>(); GPIEManager->Start();
	auto& R = FMonolithToolRegistry::Get();
	R.RegisterAction(TEXT("pie"), TEXT("capabilities"), TEXT("Read implemented PIE session capabilities and registered observation providers. No PIE start, input, or asset mutation."), FMonolithActionHandler::CreateStatic(&Capabilities), FParamSchemaBuilder().Build());
	R.RegisterAction(TEXT("pie"), TEXT("list_targets"), TEXT("Discover exact live PIE World/Controller/Pawn handles in this process. Server targets are read-only; no automatic authority pairing. Handles expire on end play or repossession."), FMonolithActionHandler::CreateStatic(&ListTargets), FParamSchemaBuilder().Build());
	R.RegisterAction(TEXT("pie"), TEXT("open_session"), TEXT("Attach to an explicitly selected live PIE target. Does not own/start/stop PIE or change settings. Observe mode is default; control mode takes an exclusive PC input lease. Returns an owner control_token. The selected PIE must already be authorized for observation/control."), FMonolithActionHandler::CreateStatic(&Open),
		FParamSchemaBuilder().Required(TEXT("target_id"), TEXT("string"), TEXT("Exact handle from list_targets."))
		.Optional(TEXT("mode"), TEXT("string"), TEXT("observe (default) or control."), TEXT("observe"))
		.Optional(TEXT("observation_target_ids"), TEXT("array"), TEXT("Up to 8 exact additional handles, e.g. an explicitly identified same-process Authority; not an automatic pair."))
		.Optional(TEXT("providers"), TEXT("array"), TEXT("Up to 8 provider names; opt-in, no custom provider is sampled by default."))
		.Optional(TEXT("provider_options"), TEXT("object"), TEXT("Provider-name keyed configuration, at most 16Ki TCHARs; validated before attachment."))
		.Optional(TEXT("wall_timeout_seconds"), TEXT("number"), TEXT("1..600; expires even if the game is paused."), TEXT("60"))
		.Optional(TEXT("sample_interval_seconds"), TEXT("number"), TEXT("Game-time sampling interval 0..10; 0 means each advancing world tick."), TEXT("0.033333333333"))
		.Optional(TEXT("observe_game_seconds"), TEXT("number"), TEXT("Observe-mode game duration, 0.001..120."), TEXT("5")).Build());
	auto OwnerSchema = [] { return FParamSchemaBuilder().Required(TEXT("session_id"), TEXT("string"), TEXT("Session returned by open_session.")).Required(TEXT("control_token"), TEXT("string"), TEXT("Owner token returned at creation.")); };
	R.RegisterAction(TEXT("pie"), TEXT("run_steps"), TEXT("Queue a fully validated controller_key scenario; return immediately. One step per advancing target-world tick; waits use game seconds, not tool waits. This does not prove input consumption or business success. Supported ops: key_down/key_up/tap/set_axis/mouse_delta/wait/wait_until."), FMonolithActionHandler::CreateStatic(&Run),
		OwnerSchema().Required(TEXT("schema"), TEXT("string"), TEXT("monolith.pie.scenario.v1"))
		.Required(TEXT("steps"), TEXT("array"), TEXT("1..256 typed steps; see the monolith-pie-testing session contract for face_yaw and move_to."))
		.Optional(TEXT("bindings"), TEXT("object"), TEXT("Up to 64 semantic FKey bindings. Navigation uses mouse_x and, for movement, forward/backward/left/right.")).Build());
	R.RegisterAction(TEXT("pie"), TEXT("poll_session"), TEXT("Read a bounded evidence cursor page and current cleanup/writer status. Poll does not advance the game or produce samples. ring_gap reports overwritten in-memory records; JSONL may still retain them."), FMonolithActionHandler::CreateStatic(&Poll),
		FParamSchemaBuilder().Required(TEXT("session_id"), TEXT("string"), TEXT("Session id.")).Optional(TEXT("after_sequence"), TEXT("number"), TEXT("Exclusive sequence cursor; 0 initially."), TEXT("0")).Optional(TEXT("limit"), TEXT("number"), TEXT("1..32 records."), TEXT("16")).Build());
	R.RegisterAction(TEXT("pie"), TEXT("cancel_session"), TEXT("Idempotently stop this retained session and submit releases/zeros for its own inputs only. Never stops PIE. Poll writer_finished before close."), FMonolithActionHandler::CreateStatic(&Cancel), OwnerSchema().Build());
	R.RegisterAction(TEXT("pie"), TEXT("close_session"), TEXT("Cancel if active, then forget only after the asynchronous writer has finished. closed=false means poll and retry; terminal evidence stays on disk. Does not stop PIE."), FMonolithActionHandler::CreateStatic(&Close), OwnerSchema().Build());
}

void FMonolithPIEActions::Shutdown()
{
	GPIEManager.Reset();
	FMonolithToolRegistry::Get().UnregisterNamespace(TEXT("pie"));
}
