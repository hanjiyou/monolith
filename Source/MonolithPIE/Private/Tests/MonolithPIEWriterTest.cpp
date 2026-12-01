#if WITH_DEV_AUTOMATION_TESTS
#include "../MonolithPIEWriter.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMonolithPIEWriterTest, "Monolith.PIE.Evidence.WriterDrainsFIFO",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMonolithPIEWriterTest::RunTest(const FString&)
{
    const FString Directory = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Automation/MonolithPIE"), FGuid::NewGuid().ToString(EGuidFormats::Digits));
    if (!TestTrue(TEXT("create owned evidence directory"), IFileManager::Get().MakeDirectory(*Directory, true))) return false;
    FString Expected;
    {
        FMonolithPIEWriter Writer(Directory);
        if (!TestTrue(TEXT("start value-only writer"), Writer.Start())) return false;
        for (int32 Index = 0; Index < 64; ++Index)
        {
            const FString Row = FString::Printf(TEXT("{\"sequence\":%d,\"value\":\"evidence\"}\n"), Index + 1);
            Expected += Row;
            TestTrue(TEXT("enqueue bounded FIFO record"), Writer.Enqueue(TEXT("frames.jsonl"), Row));
        }
        TestTrue(TEXT("enqueue terminal summary"), Writer.Enqueue(TEXT("summary.json"), TEXT("{\"status\":\"test\"}\n"), true));
        Writer.RequestFinish();
        TestFalse(TEXT("no enqueue after finish requested"), Writer.Enqueue(TEXT("frames.jsonl"), TEXT("late\n")));
        // Destruction drains/flushes the writer before code may unload; no UObject work is pending.
    }
    FString Actual, Summary;
    TestTrue(TEXT("read completed stream"), FFileHelper::LoadFileToString(Actual, *FPaths::Combine(Directory, TEXT("frames.jsonl"))));
    TestEqual(TEXT("FIFO bytes complete without dropped records"), Actual, Expected);
    TestTrue(TEXT("terminal record persisted"), FFileHelper::LoadFileToString(Summary, *FPaths::Combine(Directory, TEXT("summary.json"))));
    TestEqual(TEXT("terminal content intact"), Summary, FString(TEXT("{\"status\":\"test\"}\n")));
    {
        FMonolithPIEWriter NotStarted(Directory);
        TestFalse(TEXT("oversized queue item rejected before any file write"), NotStarted.Enqueue(TEXT("frames.jsonl"), FString::ChrN(3 * 1024 * 1024, TEXT('X'))));
    }
    return !HasAnyErrors();
}
#endif
