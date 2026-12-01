#pragma once

#include "CoreMinimal.h"
#include "MonolithToolRegistry.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "MonolithAnimationRuntimeActions.generated.h"

#pragma region "RHEA CODE BEGIN"
class UAnimInstance;

/** 精确运行实例上的有界名称查询，不接受对象路径或可执行表达式。 */
USTRUCT(BlueprintType)
struct FMonolithAnimStateNameQuery
{
	GENERATED_BODY()
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Monolith|Animation Runtime")
	FName StateMachineName = NAME_None;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Monolith|Animation Runtime")
	FName StateName = NAME_None;
};

/** 名称成员关系与唯一性，与状态是否激活相互独立。 */
UENUM(BlueprintType)
enum class EMonolithAnimStateNameStatus : uint8
{
	Unique,
	InvalidName,
	MissingMachine,
	AmbiguousMachine,
	MissingState,
	AmbiguousState
};

/** StateMatchCount 统计所有同名机器中的同名状态，索引仅在 Unique 时有效。 */
USTRUCT(BlueprintType)
struct FMonolithAnimStateNameResolution
{
	GENERATED_BODY()
	UPROPERTY(BlueprintReadOnly, Category = "Monolith|Animation Runtime")
	FName StateMachineName = NAME_None;
	UPROPERTY(BlueprintReadOnly, Category = "Monolith|Animation Runtime")
	FName StateName = NAME_None;
	UPROPERTY(BlueprintReadOnly, Category = "Monolith|Animation Runtime")
	EMonolithAnimStateNameStatus Status = EMonolithAnimStateNameStatus::InvalidName;
	UPROPERTY(BlueprintReadOnly, Category = "Monolith|Animation Runtime")
	int32 MachineMatchCount = 0;
	UPROPERTY(BlueprintReadOnly, Category = "Monolith|Animation Runtime")
	int32 StateMatchCount = 0;
	UPROPERTY(BlueprintReadOnly, Category = "Monolith|Animation Runtime")
	int32 MachineIndex = INDEX_NONE;
	UPROPERTY(BlueprintReadOnly, Category = "Monolith|Animation Runtime")
	int32 StateIndex = INDEX_NONE;
};

/** 同步只读结果，调用方应核对实际对象身份；不保存实例或建立跨帧缓存。 */
USTRUCT(BlueprintType)
struct FMonolithAnimStateNameBatch
{
	GENERATED_BODY()
	UPROPERTY(BlueprintReadOnly, Category = "Monolith|Animation Runtime")
	bool bSucceeded = false;
	UPROPERTY(BlueprintReadOnly, Category = "Monolith|Animation Runtime")
	FString Error;
	UPROPERTY(BlueprintReadOnly, Category = "Monolith|Animation Runtime")
	TObjectPtr<UAnimInstance> AnimInstance = nullptr;
	UPROPERTY(BlueprintReadOnly, Category = "Monolith|Animation Runtime")
	TObjectPtr<UClass> AnimClass = nullptr;
	UPROPERTY(BlueprintReadOnly, Category = "Monolith|Animation Runtime")
	TArray<FMonolithAnimStateNameResolution> Results;
};

/** 同一游戏线程采样回调可直接使用的 Monolith 只读原生接口。 */
UCLASS()
class MONOLITHANIMATION_API UMonolithAnimationRuntimeLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()
public:
	/**
	 * @brief 解析当前已挂接 PIE 实例的机器/状态名称和独立匹配数，不修改动画。
	 * @param InQueries 1..32 对名称，每个名称最多 128 字符。
	 * @return bSucceeded 表示批量调用有效，各项 Status 独立描述缺失或重复。
	 * @remarks 仅游戏线程、已注册组件的当前实例可调用；失败不得使用默认索引。
	 */
	UFUNCTION(BlueprintCallable, Category = "Monolith|Animation Runtime")
	static FMonolithAnimStateNameBatch ResolveAnimStateNames(UAnimInstance* InAnimInstance,
		const TArray<FMonolithAnimStateNameQuery>& InQueries);
};
#pragma endregion

/**
 * PIE-runtime animation telemetry actions for Monolith.
 *
 * Modeled on FMonolithLogicDriverRuntimeActions — resolves a live PIE actor's
 * USkeletalMeshComponent + UAnimInstance and reports live state (active state
 * machine state, montage, requested anim-instance variables, bone/socket
 * transforms). Read-only sampling; no graph mutation.
 */
class FMonolithAnimationRuntimeActions
{
public:
	static void RegisterActions(FMonolithToolRegistry& Registry);

private:
	static FMonolithActionResult HandleSamplePIEAnimInstance(const TSharedPtr<FJsonObject>& Params);
};
