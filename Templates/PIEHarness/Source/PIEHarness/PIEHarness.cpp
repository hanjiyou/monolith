#include "HarnessTypes.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "EnhancedInputComponent.h"
#include "EnhancedInputSubsystems.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/PlayerStart.h"
#include "InputAction.h"
#include "InputMappingContext.h"
#include "Modules/ModuleManager.h"
#include "UObject/ConstructorHelpers.h"

IMPLEMENT_PRIMARY_GAME_MODULE(FDefaultGameModuleImpl, PIEHarness, "PIEHarness");

void UHarnessAnimInstance::NativeUpdateAnimation(float DeltaSeconds)
{
    Super::NativeUpdateAnimation(DeltaSeconds);
    if (const APawn* Pawn = TryGetPawnOwner()) ObservedSpeed = Pawn->GetVelocity().Size();
    ++ObservationUpdates;
}

void AHarnessController::PostProcessInput(float DeltaTime, bool bGamePaused)
{
    Super::PostProcessInput(DeltaTime, bGamePaused);
    ++ProcessedInputBatches;
}

AHarnessCharacter::AHarnessCharacter()
{
    PrimaryActorTick.bCanEverTick = true;
    GetCharacterMovement()->MaxWalkSpeed = 400;
    static ConstructorHelpers::FObjectFinder<USkeletalMesh> Cube(TEXT("/Engine/EngineMeshes/SkeletalCube.SkeletalCube"));
    if (Cube.Succeeded()) GetMesh()->SetSkeletalMesh(Cube.Object);
    GetMesh()->SetAnimInstanceClass(UHarnessAnimInstance::StaticClass());
    GetMesh()->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
}

void AHarnessCharacter::SetupPlayerInputComponent(UInputComponent* Input)
{
    Super::SetupPlayerInputComponent(Input);
    auto* Enhanced = Cast<UEnhancedInputComponent>(Input);
    auto* PC = Cast<APlayerController>(GetController());
    auto* Subsystem = PC ? ULocalPlayer::GetSubsystemFromController<UEnhancedInputLocalPlayerSubsystem>(PC) : nullptr;
    if (!Enhanced || !Subsystem) { InputRoute = TEXT("MissingEnhancedInput"); return; }
    MoveAction = NewObject<UInputAction>(this); MoveAction->ValueType = EInputActionValueType::Axis1D;
    JumpAction = NewObject<UInputAction>(this); JumpAction->ValueType = EInputActionValueType::Boolean;
    Mapping = NewObject<UInputMappingContext>(this); Mapping->MapKey(MoveAction, EKeys::W); Mapping->MapKey(JumpAction, EKeys::SpaceBar);
    Subsystem->AddMappingContext(Mapping, 0);
    Enhanced->BindAction(MoveAction, ETriggerEvent::Triggered, this, &AHarnessCharacter::Move);
    Enhanced->BindAction(MoveAction, ETriggerEvent::Completed, this, &AHarnessCharacter::MoveComplete);
    Enhanced->BindAction(JumpAction, ETriggerEvent::Started, this, &AHarnessCharacter::JumpStarted);
    Enhanced->BindAction(JumpAction, ETriggerEvent::Completed, this, &AHarnessCharacter::JumpEnded);
    InputRoute = TEXT("EnhancedInputKeyMapping");
}

void AHarnessCharacter::Move(const FInputActionValue& Value)
{
    const bool Held = Value.Get<float>() > 0.1f;
    if (Held && !ForwardHeld) ++ForwardPresses;
    ForwardHeld = Held;
}
void AHarnessCharacter::MoveComplete(const FInputActionValue&) { ForwardHeld = false; ++ForwardReleases; }
void AHarnessCharacter::JumpStarted(const FInputActionValue&) { ++JumpPresses; Jump(); }
void AHarnessCharacter::JumpEnded(const FInputActionValue&) { StopJumping(); }
void AHarnessCharacter::Tick(float DeltaSeconds)
{
    Super::Tick(DeltaSeconds);
    if (ForwardHeld) AddMovementInput(FVector::ForwardVector, 1.0f);
}
FString AHarnessCharacter::GetFixtureStatus() const
{
    return FString::Printf(TEXT("{\"forward_held\":%s,\"presses\":%d,\"releases\":%d,\"jump_presses\":%d}"),
        ForwardHeld ? TEXT("true") : TEXT("false"), ForwardPresses, ForwardReleases, JumpPresses);
}

AHarnessFloor::AHarnessFloor()
{
    bReplicates = true; bAlwaysRelevant = true; SetReplicateMovement(true);
    GetStaticMeshComponent()->SetMobility(EComponentMobility::Movable);
    static ConstructorHelpers::FObjectFinder<UStaticMesh> Cube(TEXT("/Engine/BasicShapes/Cube.Cube"));
    if (Cube.Succeeded()) GetStaticMeshComponent()->SetStaticMesh(Cube.Object);
    SetActorScale3D(FVector(40,40,0.2));
    GetStaticMeshComponent()->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
}

AHarnessGameMode::AHarnessGameMode()
{
    DefaultPawnClass = AHarnessCharacter::StaticClass(); PlayerControllerClass = AHarnessController::StaticClass();
}
void AHarnessGameMode::InitGame(const FString& MapName, const FString& Options, FString& ErrorMessage)
{
    Super::InitGame(MapName, Options, ErrorMessage);
    GetWorld()->SpawnActor<AHarnessFloor>(FVector(0,0,-10), FRotator::ZeroRotator);
    GetWorld()->SpawnActor<APlayerStart>(FVector(0,0,120), FRotator::ZeroRotator);
}
