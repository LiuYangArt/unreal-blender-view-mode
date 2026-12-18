#pragma once

#include "CoreMinimal.h"
#include "Framework/Application/IInputProcessor.h"
#include "InputCoreTypes.h"
#include "Rigs/RigHierarchyDefines.h"

class AActor;
class FControlRigEditMode;
class FEditorModeTools;
class FEditorViewportClient;
class FUnrealBlenderViewModeModule;
class SBlenderViewportOverlay;
class SEditorViewport;
class UControlRig;
class USceneComponent;
class USkinnedMeshComponent;
class UStaticMesh;
class FControlRigInteractionScope;

enum class EBlenderNavMode : uint8
{
	None,
	Orbit,
	Pan,
	Zoom
};

enum class EBlenderTransformMode : uint8
{
	None,
	Translate,
	Rotate,
	Scale
};

enum class EBlenderAxisConstraint : uint8
{
	None,
	AxisX,
	AxisY,
	AxisZ,
	PlaneYZ, // Shift+X (exclude X)
	PlaneXZ, // Shift+V / Shift+Y (exclude Y)
	PlaneXY  // Shift+Z (exclude Z)
};

enum class EBlenderConstraintSpace : uint8
{
	Global,
	Local
};

enum class EBlenderSnapKind : uint8
{
	None,
	Vertex,
	EdgeCenter,
	Edge,
	Control,
	Surface,
	Plane
};

class FBlenderViewModeInputProcessor : public IInputProcessor
{
public:
	explicit FBlenderViewModeInputProcessor(FUnrealBlenderViewModeModule& InModule);
	virtual ~FBlenderViewModeInputProcessor() override;

	// IInputProcessor interface
	virtual void Tick(const float DeltaTime, FSlateApplication& SlateApp, TSharedRef<ICursor> Cursor) override;
	virtual bool HandleKeyDownEvent(FSlateApplication& SlateApp, const FKeyEvent& InKeyEvent) override;
	virtual bool HandleKeyUpEvent(FSlateApplication& SlateApp, const FKeyEvent& InKeyEvent) override;
	virtual bool HandleMouseMoveEvent(FSlateApplication& SlateApp, const FPointerEvent& MouseEvent) override;
	virtual bool HandleMouseButtonDownEvent(FSlateApplication& SlateApp, const FPointerEvent& MouseEvent) override;
	virtual bool HandleMouseButtonUpEvent(FSlateApplication& SlateApp, const FPointerEvent& MouseEvent) override;
	virtual bool HandleMouseWheelOrGestureEvent(
		FSlateApplication& SlateApp,
		const FPointerEvent& InWheelEvent,
		const FPointerEvent* InGestureEvent) override;
	virtual const TCHAR* GetDebugName() const override { return TEXT("BlenderViewModeInputProcessor"); }

	void CancelActiveOperations();
	void SyncGizmoVisibility();
	void RestoreAllHiddenGizmos();

private:
	struct FControlSnapshot
	{
		TWeakObjectPtr<UControlRig> Rig;
		FRigElementKey Key;
		FTransform ComponentTransform = FTransform::Identity;
		FTransform InitialLocalTransform = FTransform::Identity;
		FTransform InitialRigGlobalTransform = FTransform::Identity;
		FTransform InitialWorldTransform = FTransform::Identity;
		FVector InitialEulerAngles = FVector::ZeroVector;
		ERigControlType ControlType = ERigControlType::EulerTransform;
	};

	struct FActorSnapshot
	{
		TWeakObjectPtr<AActor> Actor;
		FTransform InitialWorldTransform = FTransform::Identity;
	};

	struct FComponentSnapshot
	{
		TWeakObjectPtr<USceneComponent> Component;
		FTransform InitialWorldTransform = FTransform::Identity;
	};

	// --- Context & Viewport helpers ---
	bool IsModeEffectivelyActive(FEditorViewportClient* ViewportClient) const;
	bool IsTextInputFocused(FSlateApplication& SlateApp) const;
	bool IsEditorViewportValid(FEditorViewportClient* VC) const;
	FEditorViewportClient* FindViewportUnderCursor(FSlateApplication& SlateApp, const FVector2D& ScreenPos, bool bRequireViewportSurface) const;
	FEditorViewportClient* FindActiveViewportForKeyboard(FSlateApplication& SlateApp) const;
	bool IsControlRigModeActive(FEditorViewportClient* VC, FControlRigEditMode** OutEditMode = nullptr) const;

	// --- Projection & Auto Depth ---
	bool ScreenToViewportPixel(FEditorViewportClient* VC, const FVector2D& ScreenPos, FVector2D& OutPixelPos) const;
	bool DeprojectViewportPixel(FEditorViewportClient* VC, const FVector2D& PixelPos, FVector& OutOrigin, FVector& OutDir) const;
	bool ProjectWorldToOverlayLocal(FEditorViewportClient* VC, const FVector& WorldPos, FVector2D& OutLocalPos) const;
	FVector ResolveAutoDepthPivot(FEditorViewportClient* VC, const FVector2D& ScreenPos) const;

	// --- Navigation ---
	EBlenderNavMode DetermineNavMode(const FPointerEvent& MouseEvent, bool bFromButtonDown) const;
	void BeginNavigation(FEditorViewportClient* VC, EBlenderNavMode Mode, const FPointerEvent& MouseEvent);
	void UpdateNavigation(const FPointerEvent& MouseEvent);
	void EndNavigation();
	void ApplyWheelZoom(FEditorViewportClient* VC, const FPointerEvent& WheelEvent);

	// --- Modal Transform ---
	bool BeginModalTransform(FEditorViewportClient* VC, EBlenderTransformMode Mode, const FVector2D& CursorScreenPos);
	void SwitchModalTransformMode(EBlenderTransformMode NewMode);
	void ToggleAxisConstraint(EBlenderAxisConstraint SingleAxis, bool bPlaneLock);
	void ClearAxisConstraint();
	bool TryHandleNumericKey(const FKey& Key);
	void UpdateModalTransform(const FVector2D& CursorScreenPos, bool bShiftHeld, bool bCtrlHeld);
	void FlushPendingModalMoveUpdate();
	void RebuildIgnoredTargetsCache();
	void ResetPreviewTransformCache();
	void ApplyModalTransformFromState(bool bFinalCommit);
	void ConfirmModalTransform();
	void CancelModalTransform();

	// --- Dynamic Snap Base / Temporary Pivot (B key) ---
	void BeginPickSnapBase(const FVector2D& CursorScreenPos);
	void UpdatePickSnapBase(const FVector2D& CursorScreenPos, bool bCtrlHeld);
	void ConfirmPickSnapBase(const FVector2D& CursorScreenPos);
	void CancelPickSnapBase();
	void ClearLockedSnapObb();
	void TryLockHoverSnapObb();
	bool ProbeSnapPoint(
		FEditorViewportClient* VC,
		const FVector2D& ScreenPos,
		bool bIgnoreDraggedTargets,
		FVector& OutWorldPos,
		EBlenderSnapKind& OutKind) const;
	void RestoreTargetsToInitialPoseForPreview();
	void RefreshPivotPixelBaseline(FEditorViewportClient* VC, const FVector2D& CursorPixelPos);

	// --- Clear Transform (Alt+G/R/S) ---
	bool ExecuteClearTransform(FEditorViewportClient* VC, EBlenderTransformMode ClearMode);

	// --- Overlay ---
	void AttachOverlay(FEditorViewportClient* VC);
	void DetachOverlay();
	void RefreshOverlay();

	// --- Transform Math helpers ---
	bool IsMoveTargetSnapActive() const;
	bool IsRotateGridSnapActive() const;
	bool IsScaleGridSnapActive() const;
	FVector ApplyMoveGridSnap(const FVector& DeltaWorld) const;
	FVector GetConstraintAxisWorld(EBlenderAxisConstraint Axis, EBlenderConstraintSpace Space) const;
	FVector ComputeMoveDeltaWorld(FEditorViewportClient* VC) const;
	void ComputeRotateAxisAndAngleDeg(FEditorViewportClient* VC, FVector& OutAxisWorld, double& OutAngleDeg) const;
	FVector ComputeScaleFactors() const;
	bool TryParseNumericValue(double& OutValue) const;

	FUnrealBlenderViewModeModule& Module;

	// Active Navigation state
	EBlenderNavMode ActiveNavMode = EBlenderNavMode::None;
	FKey NavMouseButton = EKeys::Invalid;
	FEditorViewportClient* NavViewportClient = nullptr;
	FVector NavPivot = FVector::ZeroVector;
	FVector NavInitialViewLoc = FVector::ZeroVector;
	FRotator NavInitialViewRot = FRotator::ZeroRotator;
	FVector NavInitialLookAt = FVector::ZeroVector;
	float NavInitialOrthoZoom = 0.0f;
	double NavAccumYawDeg = 0.0;
	double NavAccumPitchDeg = 0.0;
	double NavAccumZoomDelta = 0.0;
	FVector2D NavLastMouseScreen = FVector2D::ZeroVector;

	// Active Modal Transform state
	EBlenderTransformMode TransformMode = EBlenderTransformMode::None;
	EBlenderAxisConstraint AxisConstraint = EBlenderAxisConstraint::None;
	EBlenderConstraintSpace ConstraintSpace = EBlenderConstraintSpace::Global;
	FEditorViewportClient* TransformViewportClient = nullptr;
	FControlRigEditMode* TransformControlRigMode = nullptr;
	int32 ActiveTransactionIndex = INDEX_NONE;

	FVector PivotWorld = FVector::ZeroVector;
	FQuat LocalBasisWorld = FQuat::Identity;
	FVector2D TransformStartPixel = FVector2D::ZeroVector;
	FVector2D TransformEffectivePixel = FVector2D::ZeroVector;
	FVector2D TransformLastScreenPos = FVector2D::ZeroVector;
	FVector2D PivotPixel = FVector2D::ZeroVector;
	double AccumulatedAngleRad = 0.0;
	double LastCursorAngleRad = 0.0;
	double AccumulatedScaleDist = 0.0;
	double StartScaleDist = 100.0;

	FString NumericInput;
	double LastDisplayedScalar = 0.0;
	FVector LastDisplayedVector = FVector::ZeroVector;

	// Dynamic Snap Base / Temporary Pivot (B key) state
	bool bPickingSnapBase = false;
	bool bHasCustomSnapBase = false;
	FVector HoverSnapBaseWorld = FVector::ZeroVector;
	EBlenderSnapKind HoverSnapBaseKind = EBlenderSnapKind::None;
	FVector SnapBaseWorld = FVector::ZeroVector;
	EBlenderSnapKind SnapBaseKind = EBlenderSnapKind::None;

	bool bHasActiveSnapTarget = false;
	FVector ActiveSnapTargetWorld = FVector::ZeroVector;
	EBlenderSnapKind ActiveSnapTargetKind = EBlenderSnapKind::None;
	bool bCtrlHeldDuringTransform = false;

	// Live oriented bounding box (OBB) wireframe preview & Ctrl-hold lock state
	mutable bool bHasHoverSnapObb = false;
	mutable FTransform HoverSnapObbTransform = FTransform::Identity;
	mutable FBox HoverSnapObbLocalBox = FBox(ForceInit);
	mutable FVector HoverSnapObbCorners[8] = {
		FVector::ZeroVector, FVector::ZeroVector, FVector::ZeroVector, FVector::ZeroVector,
		FVector::ZeroVector, FVector::ZeroVector, FVector::ZeroVector, FVector::ZeroVector
	};

	mutable bool bHasLockedSnapObb = false;
	mutable FTransform LockedSnapObbTransform = FTransform::Identity;
	mutable FBox LockedSnapObbLocalBox = FBox(ForceInit);
	mutable FVector LockedSnapObbCorners[8] = {
		FVector::ZeroVector, FVector::ZeroVector, FVector::ZeroVector, FVector::ZeroVector,
		FVector::ZeroVector, FVector::ZeroVector, FVector::ZeroVector, FVector::ZeroVector
	};

	TArray<FControlSnapshot> ControlSnapshots;
	TArray<FActorSnapshot> ActorSnapshots;
	TArray<FComponentSnapshot> ComponentSnapshots;
	TArray<TUniquePtr<FControlRigInteractionScope>> ControlRigScopes;

	// Precomputed ignore sets for the duration of a modal transform (avoids per-probe hierarchy traversal)
	TSet<TWeakObjectPtr<AActor>> CachedIgnoredActors;
	TSet<FRigElementKey> CachedIgnoredControls;

	// Frame-coalesced modal mouse move state (at most one snap probe + scene update per Tick)
	bool bPendingModalMoveUpdate = false;
	FVector2D PendingModalCursorScreenPos = FVector2D::ZeroVector;
	bool bPendingModalShiftHeld = false;
	bool bPendingModalCtrlHeld = false;

	// Preview change detection (skips redundant SetActorTransform / PostEditMove / Invalidate when snap result is unchanged)
	bool bHasLastAppliedPreview = false;
	EBlenderTransformMode LastAppliedPreviewMode = EBlenderTransformMode::None;
	FVector LastAppliedMoveDelta = FVector::ZeroVector;
	FVector LastAppliedRotAxis = FVector::ZAxisVector;
	double LastAppliedRotAngleDeg = 0.0;
	FVector LastAppliedScaleFactors = FVector::OneVector;
	FVector LastAppliedPivotWorld = FVector::ZeroVector;

	// Viewport Overlay
	TWeakPtr<SEditorViewport> OverlayHostViewport;
	TSharedPtr<SBlenderViewportOverlay> OverlayWidget;

	struct FCachedMeshSnapGeometry
	{
		TArray<FVector3f> UniqueVertices;
		TArray<TPair<int32, int32>> SharpEdges;
		FBox3f LocalBounds = FBox3f(ForceInit);

		// Compact CSR 3D uniform spatial grid (built for medium/large meshes)
		bool bHasSpatialGrid = false;
		FIntVector GridDims = FIntVector(1, 1, 1);
		FVector3f InvCellSize = FVector3f::OneVector;
		TArray<int32> VertCellOffsets;
		TArray<int32> VertCellIndices;
		TArray<int32> EdgeCellOffsets;
		TArray<int32> EdgeCellIndices;
		TArray<int32> LargeEdges;

		mutable uint64 LastUsedStamp = 0;
	};

	struct FCachedSkinnedSnapGeometry
	{
		TArray<FVector3f> SkinnedPositions;
		FBox3f LocalBounds = FBox3f(ForceInit);
		int32 ChosenLOD = 0;
		uint64 CachedFrameNumber = MAX_uint64;
		mutable uint64 LastUsedStamp = 0;
	};

	const FCachedMeshSnapGeometry* GetOrBuildMeshSnapGeometry(UStaticMesh* StaticMesh) const;
	const FCachedSkinnedSnapGeometry* GetOrBuildSkinnedSnapGeometry(USkinnedMeshComponent* SkinnedComp) const;

	// Tracked hidden gizmos (for clean restore on toggle-off / shutdown)
	TSet<FEditorViewportClient*> HiddenGizmoViewports;
	TSet<FEditorModeTools*> HiddenGizmoModeTools;

	// LRU per-mesh geometry cache for instant local Vertex / Edge / Edge Center snapping
	mutable TMap<TWeakObjectPtr<UStaticMesh>, FCachedMeshSnapGeometry> MeshSnapCache;
	mutable uint64 MeshSnapCacheUseCounter = 0;

	// Lightweight per-component skinned vertex cache (replaces slow scene-wide FSnappingUtils fallback)
	mutable TMap<TWeakObjectPtr<USkinnedMeshComponent>, FCachedSkinnedSnapGeometry> SkinnedSnapCache;
	mutable uint64 SkinnedSnapCacheUseCounter = 0;

	// Reusable scratch buffers for zero-allocation ProbeSnapPoint queries
	mutable TArray<int32> ScratchCandidateVerts;
	mutable TArray<int32> ScratchCandidateEdges;
	mutable TArray<uint32> ScratchVertStamps;
	mutable TArray<uint32> ScratchEdgeStamps;
	mutable uint32 ScratchQueryStamp = 0;
	mutable TArray<FVector> ScratchWorldVerts;
	mutable TArray<FVector2D> ScratchLocalVerts;
	mutable TArray<double> ScratchDepthVerts;
	mutable TArray<uint32> ScratchProjectedVertStamps;
	mutable uint32 ScratchProjectedStamp = 0;
};
