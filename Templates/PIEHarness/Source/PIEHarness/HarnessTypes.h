#pragma once
#include "CoreMinimal.h"
#include "Animation/AnimInstance.h"
#include "GameFramework/Character.h"
#include "GameFramework/GameModeBase.h"
#include "GameFramework/PlayerController.h"
#include "Engine/StaticMeshActor.h"
#include "InputActionValue.h"
#include "HarnessTypes.generated.h"

class UInputAction;
class UInputMappingContext;

UCLASS()
class UHarnessAnimInstance : public UAnimInstance
{
    GENERATED_BODY()
public:
    UPROPERTY(BlueprintReadOnly) float ObservedSpeed = 0;
    UPROPERTY(BlueprintReadOnly) int32 ObservationUpdates = 0;
    virtual void NativeUpdateAnimation(float DeltaSeconds) override;
};

UCLASS()
class AHarnessController : public APlayerController
{
    GENERATED_BODY()
public:
    UPROPERTY(BlueprintReadOnly) int32 ProcessedInputBatches = 0;
    virtual void PostProcessInput(float DeltaTime, bool bGamePaused) override;
};

UCLASS()
class AHarnessCharacter : public ACharacter
{
    GENERATED_BODY()
public:
    AHarnessCharacter();
    virtual void SetupPlayerInputComponent(UInputComponent* PlayerInputComponent) override;
    virtual void Tick(float DeltaSeconds) override;
    UPROPERTY(BlueprintReadOnly) bool ForwardHeld = false;
    UPROPERTY(BlueprintReadOnly) int32 ForwardPresses = 0;
    UPROPERTY(BlueprintReadOnly) int32 ForwardReleases = 0;
    UPROPERTY(BlueprintReadOnly) int32 JumpPresses = 0;
    UPROPERTY(BlueprintReadOnly) FString InputRoute = TEXT("NotBound");
    UPROPERTY(BlueprintReadOnly) int32 ForbiddenGetterCalls = 0;
    UFUNCTION(BlueprintPure) FString GetFixtureStatus() const;
    UFUNCTION(BlueprintPure) bool IsFixtureReady() const { return true; }
    UFUNCTION(BlueprintCallable) bool MutatingGetterProbe() { ++ForbiddenGetterCalls; return true; }
    UFUNCTION(BlueprintPure) bool GetterWithInput(int32 Value) const { return Value != 0; }
    UFUNCTION(BlueprintPure) int32 UnsupportedGetterType() const { return 1; }
private:
    UPROPERTY() TObjectPtr<UInputAction> MoveAction;
    UPROPERTY() TObjectPtr<UInputAction> JumpAction;
    UPROPERTY() TObjectPtr<UInputMappingContext> Mapping;
    void Move(const FInputActionValue& Value);
    void MoveComplete(const FInputActionValue& Value);
    void JumpStarted(const FInputActionValue& Value);
    void JumpEnded(const FInputActionValue& Value);
};

UCLASS()
class AHarnessFloor : public AStaticMeshActor
{
    GENERATED_BODY()
public:
    AHarnessFloor();
};

UCLASS()
class AHarnessGameMode : public AGameModeBase
{
    GENERATED_BODY()
public:
    AHarnessGameMode();
    virtual void InitGame(const FString& MapName, const FString& Options, FString& ErrorMessage) override;
};
