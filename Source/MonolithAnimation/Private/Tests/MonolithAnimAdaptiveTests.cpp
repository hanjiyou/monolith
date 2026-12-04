#if WITH_DEV_AUTOMATION_TESTS

#include "../MonolithAnimAdaptiveTypes.h"
#include "../MonolithAnimBindingTracker.h"
#include "../MonolithPIEAdaptiveAnimationProvider.h"
#include "Animation/AnimInstance.h"
#include "CoreGlobals.h"
#include "Misc/AutomationTest.h"
#include "Templates/UnrealTemplate.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FMonolithAnimAdaptiveSelectorStalenessAndCacheTest,
	"Monolith.Animation.Adaptive.SelectorStalenessAndCache",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMonolithAnimAdaptiveSelectorStalenessAndCacheTest::RunTest(const FString&)
{
	using namespace MonolithAnimAdaptive;

	// 1. Reversed AnimNodeProperties index domain round-trip
	TestEqual(TEXT("AllocatedIndex 0 maps to last property slot"), AllocatedIndexToPropertyArrayPos(0, 10), 9);
	TestEqual(TEXT("AllocatedIndex 9 maps to slot 0"), AllocatedIndexToPropertyArrayPos(9, 10), 0);
	TestEqual(TEXT("Out of range AllocatedIndex returns INDEX_NONE"), AllocatedIndexToPropertyArrayPos(10, 10), INDEX_NONE);
	TestEqual(TEXT("PropertyArrayPos round-trips back to AllocatedIndex"), PropertyArrayPosToAllocatedIndex(6, 10), 3);

	// 2. Duplicate class multi-instance disambiguation
	TArray<FAttachedAnimInstanceDescriptor> Inventory;
	{
		FAttachedAnimInstanceDescriptor Main;
		Main.Role = TEXT("main");
		Main.InstancePath = TEXT("/Game/Test:Mesh.ABP_Main_C_0");
		Main.InstanceUniqueId = 100;
		Main.ClassPath = TEXT("/Game/Test/ABP_Main.ABP_Main_C");
		Main.CompileGeneration = 1;
		Main.CompiledLayoutFingerprint = TEXT("fp_main");
		Inventory.Add(Main);

		FAttachedAnimInstanceDescriptor LinkedA;
		LinkedA.Role = TEXT("linked");
		LinkedA.InstancePath = TEXT("/Game/Test:Mesh.ABP_SharedLayer_C_0");
		LinkedA.InstanceUniqueId = 101;
		LinkedA.ClassPath = TEXT("/Game/Test/ABP_SharedLayer.ABP_SharedLayer_C");
		LinkedA.ParentNodeProperty = TEXT("AnimGraphNode_LinkedAnimLayer_0");
		LinkedA.LayerName = TEXT("UpperBody");
		LinkedA.InstanceOrdinalWithinClass = 0;
		LinkedA.CompileGeneration = 1;
		LinkedA.CompiledLayoutFingerprint = TEXT("fp_layer");
		Inventory.Add(LinkedA);

		FAttachedAnimInstanceDescriptor LinkedB = LinkedA;
		LinkedB.InstancePath = TEXT("/Game/Test:Mesh.ABP_SharedLayer_C_1");
		LinkedB.InstanceUniqueId = 102;
		LinkedB.ParentNodeProperty = TEXT("AnimGraphNode_LinkedAnimLayer_1");
		LinkedB.LayerName = TEXT("Additive");
		LinkedB.InstanceOrdinalWithinClass = 1;
		Inventory.Add(LinkedB);

		FAttachedAnimInstanceDescriptor Post;
		Post.Role = TEXT("postprocess");
		Post.InstancePath = TEXT("/Game/Test:Mesh.ABP_Post_C_0");
		Post.InstanceUniqueId = 103;
		Post.ClassPath = TEXT("/Game/Test/ABP_Post.ABP_Post_C");
		Post.CompileGeneration = 1;
		Post.CompiledLayoutFingerprint = TEXT("fp_post");
		Inventory.Add(Post);
	}

	// Class-only selector on duplicated class MUST report Ambiguous, never pick first.
	FInstanceSelectorSpec AmbiguousSpec;
	AmbiguousSpec.Alias = TEXT("dup");
	AmbiguousSpec.ClassPath = TEXT("/Game/Test/ABP_SharedLayer.ABP_SharedLayer_C");
	const FSelectorMatchResult AmbiguousMatch = MatchInstanceSelector(Inventory, AmbiguousSpec);
	TestEqual(TEXT("Duplicate class selector reports Ambiguous"), AmbiguousMatch.Status, ESelectorMatchStatus::Ambiguous);
	TestEqual(TEXT("Duplicate class reports 2 candidates"), AmbiguousMatch.CandidateIndices.Num(), 2);

	// Adding parent_node_property disambiguates uniquely.
	FInstanceSelectorSpec ExactLinkedSpec = AmbiguousSpec;
	ExactLinkedSpec.ParentNodeProperty = TEXT("AnimGraphNode_LinkedAnimLayer_1");
	const FSelectorMatchResult ExactMatch = MatchInstanceSelector(Inventory, ExactLinkedSpec);
	TestEqual(TEXT("ParentNodeProperty disambiguates uniquely"), ExactMatch.Status, ESelectorMatchStatus::Unique);
	TestEqual(TEXT("Matched second instance index"), ExactMatch.MatchedIndex, 2);

	// Role selector isolates postprocess cleanly.
	FInstanceSelectorSpec PostSpec;
	PostSpec.Alias = TEXT("post");
	PostSpec.Role = TEXT("postprocess");
	const FSelectorMatchResult PostMatch = MatchInstanceSelector(Inventory, PostSpec);
	TestEqual(TEXT("PostProcess role resolves uniquely"), PostMatch.Status, ESelectorMatchStatus::Unique);
	TestEqual(TEXT("Matched postprocess index"), PostMatch.MatchedIndex, 3);

	// 3. Attachment signature detects uncompiled linked-layer rebind and same-path recompile layout change.
	const FString SigBefore = ComputeAttachmentSignatureFromDescriptors(TEXT("/Game/Test:Mesh"), Inventory);
	TArray<FAttachedAnimInstanceDescriptor> AfterRecompile = Inventory;
	AfterRecompile[1].CompiledLayoutFingerprint = TEXT("fp_layer_v2");
	const FString SigAfterRecompile = ComputeAttachmentSignatureFromDescriptors(TEXT("/Game/Test:Mesh"), AfterRecompile);
	TestNotEqual(TEXT("Same-path layout change invalidates attachment signature"), SigBefore, SigAfterRecompile);

	TArray<FAttachedAnimInstanceDescriptor> AfterRebind = Inventory;
	AfterRebind[2].InstanceUniqueId = 999; // Rebound new instance at same path/class
	const FString SigAfterRebind = ComputeAttachmentSignatureFromDescriptors(TEXT("/Game/Test:Mesh"), AfterRebind);
	TestNotEqual(TEXT("Uncompiled linked rebind invalidates attachment signature"), SigBefore, SigAfterRebind);

	// 4. Staleness evaluator catches compile_in_progress, compile_generation, layout, and attachment changes.
	FBindingStalenessCheckInput CleanIn;
	CleanIn.ExpectedAttachmentSignature = SigBefore;
	CleanIn.ActualAttachmentSignature = SigBefore;
	CleanIn.ExpectedAttachmentEpoch = 1;
	CleanIn.ActualAttachmentEpoch = 1;
	CleanIn.ExpectedClassLayoutFingerprint = TEXT("fp_layer");
	CleanIn.ActualClassLayoutFingerprint = TEXT("fp_layer");
	CleanIn.ExpectedCompileGeneration = 1;
	CleanIn.ActualCompileGeneration = 1;
	TestFalse(TEXT("Matching binding is not stale"), EvaluateBindingStaleness(CleanIn).bStale);

	FBindingStalenessCheckInput LayoutDrift = CleanIn;
	LayoutDrift.ActualClassLayoutFingerprint = TEXT("fp_layer_v2");
	const FBindingStalenessCheckResult DriftRes = EvaluateBindingStaleness(LayoutDrift);
	TestTrue(TEXT("Layout drift marks binding stale"), DriftRes.bStale);
	TestEqual(TEXT("Primary reason identifies layout change"), DriftRes.PrimaryReason, FString(TEXT("class_layout_fingerprint_changed")));

	// 5. Provider ValidateOptions enforces strict schema and TCHAR budget bounds.
	FMonolithPIEAdaptiveAnimationProvider Provider;
	FString Err;
	TSharedPtr<FJsonObject> BadOpts = MakeShared<FJsonObject>();
	TestFalse(TEXT("Empty options rejected"), Provider.ValidateOptions(BadOpts, Err));

	TSharedPtr<FJsonObject> ValidOpts = MakeShared<FJsonObject>();
	ValidOpts->SetStringField(TEXT("component_name"), TEXT("CharacterMesh0"));
	ValidOpts->SetNumberField(TEXT("max_output_chars"), 48000);
	TSharedPtr<FJsonObject> InstObj = MakeShared<FJsonObject>();
	InstObj->SetStringField(TEXT("alias"), TEXT("main_anim"));
	InstObj->SetStringField(TEXT("role"), TEXT("main"));
	TArray<TSharedPtr<FJsonValue>> InstArr;
	InstArr.Add(MakeShared<FJsonValueObject>(InstObj));
	ValidOpts->SetArrayField(TEXT("instances"), InstArr);
	TestTrue(TEXT("Valid bounded options accepted"), Provider.ValidateOptions(ValidOpts, Err));

	ValidOpts->SetNumberField(TEXT("max_output_chars"), 70000);
	TestFalse(TEXT("Budget exceeding 56000 soft cap rejected"), Provider.ValidateOptions(ValidOpts, Err));

	ValidOpts->SetNumberField(TEXT("max_output_chars"), 48000);
	ValidOpts->SetStringField(TEXT("unknown_field"), TEXT("nope"));
	TestFalse(TEXT("Unknown top-level option rejected"), Provider.ValidateOptions(ValidOpts, Err));

	// 6. Live UE5.8 compile-in-progress truth gate (no latching across suppressed broadcasts)
	TestFalse(TEXT("Ready state reports compile_in_progress=false"),
		FMonolithAnimBindingTracker::EvaluateLiveCompileInProgress(false, false, true, false, false, false));
	TestTrue(TEXT("GIsReinstancing=true blocks reads"),
		FMonolithAnimBindingTracker::EvaluateLiveCompileInProgress(true, false, true, false, false, false));
	TestTrue(TEXT("GCompilingBlueprint=true blocks reads"),
		FMonolithAnimBindingTracker::EvaluateLiveCompileInProgress(false, true, true, false, false, false));
	TestTrue(TEXT("IsGeneratedClassLayoutReady=false blocks reads"),
		FMonolithAnimBindingTracker::EvaluateLiveCompileInProgress(false, false, false, false, false, false));
	TestTrue(TEXT("UBlueprint::bBeingCompiled blocks reads"),
		FMonolithAnimBindingTracker::EvaluateLiveCompileInProgress(false, false, true, true, false, false));
	TestTrue(TEXT("UBlueprint::bQueuedForCompilation blocks reads"),
		FMonolithAnimBindingTracker::EvaluateLiveCompileInProgress(false, false, true, false, true, false));
	TestTrue(TEXT("UBlueprint::bIsRegeneratingOnLoad blocks reads"),
		FMonolithAnimBindingTracker::EvaluateLiveCompileInProgress(false, false, true, false, false, true));

	TestFalse(TEXT("Steady-state Editor reports IsGlobalCompileInProgress=false"),
		FMonolithAnimBindingTracker::IsGlobalCompileInProgress());
	{
		TGuardValue<bool> CompilingGuard(GCompilingBlueprint, true);
		TestTrue(TEXT("Live GCompilingBlueprint=true causes IsGlobalCompileInProgress=true"),
			FMonolithAnimBindingTracker::IsGlobalCompileInProgress());
	}
	TestFalse(TEXT("Exiting compile scope clears IsGlobalCompileInProgress without needing BlueprintReinstanced"),
		FMonolithAnimBindingTracker::IsGlobalCompileInProgress());

	// 7. Change-driven class layout fingerprint cache: steady frames hit cache (zero recompute); dirty forces exactly 1 recompute.
	FMonolithAnimBindingTracker& Tracker = FMonolithAnimBindingTracker::Get();
	const UClass* TestClass = UAnimInstance::StaticClass();
	const FMonolithAnimBindingTracker::FClassGenerationSnapshot FirstSnap = Tracker.ObserveClassGeneration(TestClass);
	TestFalse(TEXT("First/warmed observation returns valid fingerprint"), FirstSnap.CompiledLayoutFingerprint.IsEmpty());
	const uint64 RecomputeAfterFirst = Tracker.GetLayoutRecomputeCount();

	const FMonolithAnimBindingTracker::FClassGenerationSnapshot SecondSnap = Tracker.ObserveClassGeneration(TestClass);
	TestTrue(TEXT("Second steady-frame observation hits cache"), SecondSnap.bCacheHit);
	TestEqual(TEXT("Steady-frame observation does not recompute layout fingerprint"), Tracker.GetLayoutRecomputeCount(), RecomputeAfterFirst);
	TestEqual(TEXT("Cached fingerprint matches"), SecondSnap.CompiledLayoutFingerprint, FirstSnap.CompiledLayoutFingerprint);

	Tracker.MarkAllClassLayoutsDirty();
	const FMonolithAnimBindingTracker::FClassGenerationSnapshot ThirdSnap = Tracker.ObserveClassGeneration(TestClass);
	TestFalse(TEXT("Post-invalidation observation recomputes once"), ThirdSnap.bCacheHit);
	TestEqual(TEXT("Invalidation causes exactly one recompute"), Tracker.GetLayoutRecomputeCount(), RecomputeAfterFirst + 1);

	const FMonolithAnimBindingTracker::FClassGenerationSnapshot FourthSnap = Tracker.ObserveClassGeneration(TestClass);
	TestTrue(TEXT("Observation after recompute hits cache again"), FourthSnap.bCacheHit);
	TestEqual(TEXT("Subsequent observation does not recompute"), Tracker.GetLayoutRecomputeCount(), RecomputeAfterFirst + 1);

	// 8. Attachment fast-key equality catches instance rebind and compile generation bump.
	FAttachmentFastKey KeyA{ 2, 101, 500, 1 };
	FAttachmentFastKey KeySame{ 2, 101, 500, 1 };
	FAttachmentFastKey KeyRebound{ 2, 999, 500, 1 };
	FAttachmentFastKey KeyRecompiled{ 2, 101, 500, 2 };
	TestTrue(TEXT("Identical fast keys match"), KeyA == KeySame);
	TestFalse(TEXT("Rebound instance uid invalidates fast key"), KeyA == KeyRebound);
	TestFalse(TEXT("Bumped compile generation invalidates fast key"), KeyA == KeyRecompiled);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
