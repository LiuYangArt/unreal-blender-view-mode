#include "BlenderViewModeInputProcessor.h"

#include "BlenderViewModeSettings.h"
#include "BlenderViewportOverlay.h"
#include "UnrealBlenderViewModeModule.h"

#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "ControlRig.h"
#include "EditMode/ControlRigEditMode.h"
#include "Editor.h"
#include "EditorModeManager.h"
#include "EditorViewportClient.h"
#include "Engine/Selection.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/Actor.h"
#include "Layout/WidgetPath.h"
#include "IControlRigObjectBinding.h"
#include "LevelEditorViewport.h"
#include "Rigs/RigHierarchy.h"
#include "Runtime/Launch/Resources/Version.h"
#include "Units/Execution/RigUnit_BeginExecution.h"
#include "SceneView.h"
#include "SEditorViewport.h"
#include "Slate/SceneViewport.h"
#include "ScopedTransaction.h"
#include "SnappingUtils.h"
#include "StaticMeshResources.h"
#include "UnrealClient.h"
#include "Widgets/SViewport.h"
#include "Widgets/SWindow.h"

#define LOCTEXT_NAMESPACE "FBlenderViewModeInputProcessor"

namespace BlenderViewModeInternal
{
	struct FModalMouseDirState
	{
		double MoveAxisSign = 1.0;
		FVector MoveFreeDirWorld = FVector::ZeroVector;
		double RotateSign = 1.0;
		bool bHasMoveDir = false;
		bool bHasRotateDir = false;

		bool bFrozenForNumeric = false;
		double FrozenMoveAxisSign = 1.0;
		FVector FrozenMoveFreeDirWorld = FVector::ZeroVector;
		double FrozenRotateSign = 1.0;
		bool bFrozenHasMoveFreeDir = false;

		void Reset()
		{
			MoveAxisSign = 1.0;
			MoveFreeDirWorld = FVector::ZeroVector;
			RotateSign = 1.0;
			bHasMoveDir = false;
			bHasRotateDir = false;
			bFrozenForNumeric = false;
			FrozenMoveAxisSign = 1.0;
			FrozenMoveFreeDirWorld = FVector::ZeroVector;
			FrozenRotateSign = 1.0;
			bFrozenHasMoveFreeDir = false;
		}

		void FreezeForNumeric()
		{
			if (!bFrozenForNumeric)
			{
				bFrozenForNumeric = true;
				FrozenMoveAxisSign = bHasMoveDir ? MoveAxisSign : 1.0;
				FrozenMoveFreeDirWorld = MoveFreeDirWorld;
				bFrozenHasMoveFreeDir = bHasMoveDir && !MoveFreeDirWorld.IsNearlyZero();
				FrozenRotateSign = bHasRotateDir ? RotateSign : 1.0;
			}
		}
	};

	struct FModalMmbAxisPickState
	{
		bool bDragging = false;
		FKey TriggerButton = EKeys::Invalid;
		FVector2D StartPixel = FVector2D::ZeroVector;
		bool bDragged = false;
		bool bHadConstraintBefore = false;
		bool bPlaneMode = false;

		void Reset()
		{
			bDragging = false;
			TriggerButton = EKeys::Invalid;
			StartPixel = FVector2D::ZeroVector;
			bDragged = false;
			bHadConstraintBefore = false;
			bPlaneMode = false;
		}
	};

	static FModalMouseDirState GMouseDirState;
	static FModalMmbAxisPickState GMmbAxisPickState;

	static bool ClipLine2DToRect(const FVector2D& P0, const FVector2D& P1, const FVector2D& RectSize, FVector2D& OutA, FVector2D& OutB)
	{
		const FVector2D D = P1 - P0;
		double T0 = 0.0;
		double T1 = 1.0;

		auto ClipEdge = [&](double P, double Q) -> bool
		{
			if (FMath::Abs(P) < 1e-6)
			{
				return Q >= 0.0;
			}
			const double R = Q / P;
			if (P < 0.0)
			{
				if (R > T1) return false;
				if (R > T0) T0 = R;
			}
			else
			{
				if (R < T0) return false;
				if (R < T1) T1 = R;
			}
			return true;
		};

		if (!ClipEdge(-D.X, P0.X) ||
			!ClipEdge(D.X, RectSize.X - P0.X) ||
			!ClipEdge(-D.Y, P0.Y) ||
			!ClipEdge(D.Y, RectSize.Y - P0.Y))
		{
			return false;
		}

		OutA = P0 + D * T0;
		OutB = P0 + D * T1;
		return true;
	}

	static EBlenderAxisConstraint PickBestGlobalAxisFromDelta2D(
		FEditorViewportClient* VC,
		const FVector& PivotWorld,
		const FVector2D& Delta2D)
	{
		if (!VC || !VC->Viewport || !VC->GetScene() || Delta2D.SizeSquared() < 1.0)
		{
			return EBlenderAxisConstraint::AxisX;
		}

		FSceneViewFamilyContext ViewFamily(FSceneViewFamily::ConstructionValues(
			VC->Viewport,
			VC->GetScene(),
			VC->EngineShowFlags));
		FSceneView* SceneView = VC->CalcSceneView(&ViewFamily);
		if (!SceneView)
		{
			return EBlenderAxisConstraint::AxisX;
		}

		FVector2D PivotPx;
		if (!SceneView->WorldToPixel(PivotWorld, PivotPx))
		{
			return EBlenderAxisConstraint::AxisX;
		}

		const FVector2D DragDir = Delta2D.GetSafeNormal();
		const FVector Axes[3] = { FVector::XAxisVector, FVector::YAxisVector, FVector::ZAxisVector };
		const EBlenderAxisConstraint AxisEnums[3] = {
			EBlenderAxisConstraint::AxisX,
			EBlenderAxisConstraint::AxisY,
			EBlenderAxisConstraint::AxisZ
		};

		double BestScore = -1.0;
		EBlenderAxisConstraint BestAxis = EBlenderAxisConstraint::AxisX;
		const double ProbeStep = FMath::Max(10.0, FVector::Distance(VC->GetViewLocation(), PivotWorld) * 0.05);

		for (int32 i = 0; i < 3; ++i)
		{
			FVector2D EndPx;
			if (!SceneView->WorldToPixel(PivotWorld + Axes[i] * ProbeStep, EndPx))
			{
				continue;
			}
			FVector2D AxisDir2D = EndPx - PivotPx;
			if (AxisDir2D.SizeSquared() < 0.25)
			{
				continue;
			}
			AxisDir2D.Normalize();
			const double Score = FMath::Abs(FVector2D::DotProduct(DragDir, AxisDir2D));
			if (Score > BestScore)
			{
				BestScore = Score;
				BestAxis = AxisEnums[i];
			}
		}

		return BestAxis;
	}

	static EBlenderAxisConstraint ToPlaneConstraint(EBlenderAxisConstraint SingleAxis)
	{
		switch (SingleAxis)
		{
		case EBlenderAxisConstraint::AxisX: return EBlenderAxisConstraint::PlaneYZ;
		case EBlenderAxisConstraint::AxisY: return EBlenderAxisConstraint::PlaneXZ;
		case EBlenderAxisConstraint::AxisZ: return EBlenderAxisConstraint::PlaneXY;
		default:                            return SingleAxis;
		}
	}

	static const FLinearColor ColorAxisX(0.95f, 0.25f, 0.28f, 0.90f);
	static const FLinearColor ColorAxisY(0.32f, 0.85f, 0.35f, 0.90f);
	static const FLinearColor ColorAxisZ(0.28f, 0.58f, 0.98f, 0.90f);
	static const FLinearColor ColorAccentNeutral(0.95f, 0.56f, 0.16f, 1.0f);
	static const FLinearColor ColorSnapBase(1.0f, 0.62f, 0.12f, 0.98f);
	static const FLinearColor ColorSnapTarget(0.24f, 0.92f, 0.48f, 0.98f);

	static const TCHAR* GetSnapKindLabel(EBlenderSnapKind Kind)
	{
		switch (Kind)
		{
		case EBlenderSnapKind::Vertex:     return TEXT("Vertex");
		case EBlenderSnapKind::EdgeCenter: return TEXT("Edge Center");
		case EBlenderSnapKind::Edge:       return TEXT("Edge");
		case EBlenderSnapKind::Control:    return TEXT("Control");
		case EBlenderSnapKind::Surface:    return TEXT("Face");
		case EBlenderSnapKind::Plane:      return TEXT("Plane");
		default:                           return TEXT("");
		}
	}

	static const TCHAR* GetSnapKindShortTag(EBlenderSnapKind Kind)
	{
		switch (Kind)
		{
		case EBlenderSnapKind::Vertex:     return TEXT("VERT");
		case EBlenderSnapKind::EdgeCenter: return TEXT("MID");
		case EBlenderSnapKind::Edge:       return TEXT("EDGE");
		case EBlenderSnapKind::Control:    return TEXT("CTRL");
		case EBlenderSnapKind::Surface:    return TEXT("FACE");
		default:                           return TEXT("");
		}
	}

	static EBlenderMarkerShape GetSnapMarkerShape(EBlenderSnapKind Kind)
	{
		switch (Kind)
		{
		case EBlenderSnapKind::Vertex:
		case EBlenderSnapKind::Control:
			return EBlenderMarkerShape::Diamond;
		case EBlenderSnapKind::EdgeCenter:
			return EBlenderMarkerShape::Triangle;
		default:
			return EBlenderMarkerShape::Square;
		}
	}

	static bool GetRenderSurfaceGeometry(FEditorViewportClient* VC, FGeometry& OutGeom)
	{
		if (!VC)
		{
			return false;
		}
		TSharedPtr<SEditorViewport> Host = VC->GetEditorViewportWidget();
		if (!Host.IsValid())
		{
			return false;
		}
		if (TSharedPtr<FSceneViewport> SceneVP = Host->GetSceneViewport())
		{
			const FGeometry& Cached = SceneVP->GetCachedGeometry();
			if (Cached.GetLocalSize().X > KINDA_SMALL_NUMBER && Cached.GetLocalSize().Y > KINDA_SMALL_NUMBER)
			{
				OutGeom = Cached;
				return true;
			}
		}
		OutGeom = Host->GetTickSpaceGeometry();
		return OutGeom.GetLocalSize().X > KINDA_SMALL_NUMBER && OutGeom.GetLocalSize().Y > KINDA_SMALL_NUMBER;
	}

	static ERigControlType GetControlTypeCompat(const URigHierarchy* Hierarchy, const FRigControlElement* ControlElem)
	{
#if ENGINE_MAJOR_VERSION > 5 || (ENGINE_MAJOR_VERSION == 5 && ENGINE_MINOR_VERSION >= 9)
		return Hierarchy->GetControlSettingsTopology(ControlElem).ControlType;
#else
		return ControlElem->Settings.ControlType;
#endif
	}

	static ERigControlAnimationType GetControlAnimationTypeCompat(const URigHierarchy* Hierarchy, const FRigControlElement* ControlElem)
	{
#if ENGINE_MAJOR_VERSION > 5 || (ENGINE_MAJOR_VERSION == 5 && ENGINE_MINOR_VERSION >= 9)
		return Hierarchy->GetControlSettingsTopology(ControlElem).AnimationType;
#else
		return ControlElem->Settings.AnimationType;
#endif
	}

	static FTransform GetRigHostingWorldTransform(const UControlRig* Rig)
	{
		if (!Rig)
		{
			return FTransform::Identity;
		}
		if (TSharedPtr<IControlRigObjectBinding> Binding = Rig->GetObjectBinding())
		{
			if (UObject* BoundObj = Binding->GetBoundObject())
			{
				if (const USceneComponent* SceneComp = Cast<USceneComponent>(BoundObj))
				{
					return SceneComp->GetComponentTransform();
				}
				if (const AActor* Actor = Cast<AActor>(BoundObj))
				{
					return Actor->GetActorTransform();
				}
			}
		}
		return FTransform::Identity;
	}

	static bool IsTextWidgetType(const FName& TypeName)
	{
		static const TSet<FName> TextWidgetTypes = {
			TEXT("SEditableText"),
			TEXT("SEditableTextBox"),
			TEXT("SMultiLineEditableText"),
			TEXT("SMultiLineEditableTextBox"),
			TEXT("SSearchBox"),
			TEXT("SSpinBox"),
			TEXT("SNumericEntryBox"),
			TEXT("SSuggestionTextBox")
		};
		return TextWidgetTypes.Contains(TypeName);
	}

	static bool IntersectRayWithPlane(
		const FVector& RayOrigin,
		const FVector& RayDir,
		const FVector& PlanePoint,
		const FVector& PlaneNormal,
		bool bPerspective,
		FVector& OutHit)
	{
		const double Denom = FVector::DotProduct(RayDir, PlaneNormal);
		if (FMath::Abs(Denom) < 1e-4)
		{
			return false;
		}
		const double T = FVector::DotProduct(PlanePoint - RayOrigin, PlaneNormal) / Denom;
		if (bPerspective && T < 1.0)
		{
			return false;
		}
		OutHit = RayOrigin + RayDir * T;
		return true;
	}

	static bool ClosestPointOnLineToRay(
		const FVector& LineOrigin,
		const FVector& LineDir,
		const FVector& RayOrigin,
		const FVector& RayDir,
		bool bPerspective,
		double& OutLineParam)
	{
		const FVector W0 = LineOrigin - RayOrigin;
		const double B = FVector::DotProduct(LineDir, RayDir);
		const double Denom = 1.0 - B * B;
		if (Denom < 0.015) // Nearly parallel (~7 deg)
		{
			return false;
		}
		const double D = FVector::DotProduct(LineDir, W0);
		const double E = FVector::DotProduct(RayDir, W0);
		const double S = (B * E - D) / Denom;
		const double T = (E - B * D) / Denom;
		if (bPerspective && T < 1.0)
		{
			return false;
		}
		OutLineParam = S;
		return true;
	}
}

FBlenderViewModeInputProcessor::FBlenderViewModeInputProcessor(FUnrealBlenderViewModeModule& InModule)
	: Module(InModule)
{
}

FBlenderViewModeInputProcessor::~FBlenderViewModeInputProcessor()
{
	CancelActiveOperations();
	RestoreAllHiddenGizmos();
}

void FBlenderViewModeInputProcessor::Tick(const float DeltaTime, FSlateApplication& SlateApp, TSharedRef<ICursor> Cursor)
{
	// Keep gizmo visibility synchronized across active viewports and mode changes
	SyncGizmoVisibility();

	// Safety cleanup if a viewport closes or PIE starts while an operation is active
	if (ActiveNavMode != EBlenderNavMode::None)
	{
		if (!IsEditorViewportValid(NavViewportClient) || !Module.IsBlenderModeEnabled())
		{
			EndNavigation();
		}
	}

	if (TransformMode != EBlenderTransformMode::None)
	{
		if (!IsEditorViewportValid(TransformViewportClient) || !Module.IsBlenderModeEnabled())
		{
			CancelModalTransform();
		}
	}
}

void FBlenderViewModeInputProcessor::SyncGizmoVisibility()
{
	if (!GEditor)
	{
		return;
	}

	const bool bWantHideGlobally = Module.IsBlenderModeEnabled() && Module.IsHideGizmoEnabled();
	if (!bWantHideGlobally)
	{
		if (!HiddenGizmoViewports.IsEmpty() || !HiddenGizmoModeTools.IsEmpty())
		{
			RestoreAllHiddenGizmos();
		}
		return;
	}

	const TArray<FEditorViewportClient*>& AllClients = GEditor->GetAllViewportClients();

	// Prune destroyed viewports from tracking sets
	for (auto It = HiddenGizmoViewports.CreateIterator(); It; ++It)
	{
		if (!AllClients.Contains(*It))
		{
			It.RemoveCurrent();
		}
	}

	TSet<FEditorModeTools*> ValidModeTools;
	for (FEditorViewportClient* VC : AllClients)
	{
		if (!IsEditorViewportValid(VC))
		{
			continue;
		}
		if (FEditorModeTools* ModeTools = VC->GetModeTools())
		{
			ValidModeTools.Add(ModeTools);
		}
	}
	for (auto It = HiddenGizmoModeTools.CreateIterator(); It; ++It)
	{
		if (!ValidModeTools.Contains(*It))
		{
			It.RemoveCurrent();
		}
	}

	// Hide gizmos on all effectively active viewports; restore on inactive ones (e.g. when bOnlyActiveInAnimationMode)
	for (FEditorViewportClient* VC : AllClients)
	{
		if (!IsEditorViewportValid(VC))
		{
			continue;
		}

		const bool bShouldHideThis = IsModeEffectivelyActive(VC);
		FEditorModeTools* ModeTools = VC->GetModeTools();

		if (bShouldHideThis)
		{
			bool bChanged = false;
			if (VC->GetShowWidget())
			{
				VC->ShowWidget(false);
				bChanged = true;
			}
			HiddenGizmoViewports.Add(VC);

			if (ModeTools)
			{
				if (ModeTools->GetShowWidget())
				{
					ModeTools->SetShowWidget(false);
					bChanged = true;
				}
				HiddenGizmoModeTools.Add(ModeTools);
			}

			if (bChanged)
			{
				VC->Invalidate(false, false);
			}
		}
		else if (HiddenGizmoViewports.Contains(VC))
		{
			VC->ShowWidget(true);
			HiddenGizmoViewports.Remove(VC);
			if (ModeTools && HiddenGizmoModeTools.Contains(ModeTools))
			{
				ModeTools->SetShowWidget(true);
				HiddenGizmoModeTools.Remove(ModeTools);
			}
			VC->Invalidate(false, false);
		}
	}
}

void FBlenderViewModeInputProcessor::RestoreAllHiddenGizmos()
{
	if (!GEditor)
	{
		HiddenGizmoViewports.Reset();
		HiddenGizmoModeTools.Reset();
		return;
	}

	const TArray<FEditorViewportClient*>& AllClients = GEditor->GetAllViewportClients();

	for (FEditorViewportClient* VC : HiddenGizmoViewports)
	{
		if (AllClients.Contains(VC) && VC)
		{
			VC->ShowWidget(true);
			if (FEditorModeTools* ModeTools = VC->GetModeTools())
			{
				ModeTools->SetShowWidget(true);
				HiddenGizmoModeTools.Remove(ModeTools);
			}
			VC->Invalidate(false, false);
		}
	}

	// Restore any remaining tracked ModeTools if their viewport still exists
	for (FEditorViewportClient* VC : AllClients)
	{
		if (VC && VC->GetModeTools() && HiddenGizmoModeTools.Contains(VC->GetModeTools()))
		{
			VC->GetModeTools()->SetShowWidget(true);
			VC->Invalidate(false, false);
		}
	}

	HiddenGizmoViewports.Reset();
	HiddenGizmoModeTools.Reset();
}

void FBlenderViewModeInputProcessor::CancelActiveOperations()
{
	if (ActiveNavMode != EBlenderNavMode::None)
	{
		EndNavigation();
	}
	if (TransformMode != EBlenderTransformMode::None)
	{
		CancelModalTransform();
	}
	DetachOverlay();
}

bool FBlenderViewModeInputProcessor::IsEditorViewportValid(FEditorViewportClient* VC) const
{
	if (!VC || !VC->Viewport || !GEditor)
	{
		return false;
	}

	// Never hijack Play-In-Editor or Game worlds
	if (const UWorld* World = VC->GetWorld())
	{
		if (World->WorldType == EWorldType::PIE || World->WorldType == EWorldType::Game)
		{
			return false;
		}
	}

	if (!GEditor->GetAllViewportClients().Contains(VC))
	{
		return false;
	}

	TSharedPtr<SEditorViewport> Widget = VC->GetEditorViewportWidget();
	return Widget.IsValid() && Widget->IsVisible();
}

bool FBlenderViewModeInputProcessor::IsControlRigModeActive(FEditorViewportClient* VC, FControlRigEditMode** OutEditMode) const
{
	if (OutEditMode)
	{
		*OutEditMode = nullptr;
	}
	if (!VC)
	{
		return false;
	}
	if (FEditorModeTools* ModeTools = VC->GetModeTools())
	{
		if (FControlRigEditMode* EditMode = ModeTools->GetActiveModeTyped<FControlRigEditMode>(FControlRigEditMode::ModeName))
		{
			if (OutEditMode)
			{
				*OutEditMode = EditMode;
			}
			return true;
		}
	}
	return false;
}

bool FBlenderViewModeInputProcessor::IsModeEffectivelyActive(FEditorViewportClient* ViewportClient) const
{
	if (!Module.IsBlenderModeEnabled() || !IsEditorViewportValid(ViewportClient))
	{
		return false;
	}

	const UBlenderViewModeSettings* Settings = GetDefault<UBlenderViewModeSettings>();
	if (Settings && Settings->bOnlyActiveInAnimationMode)
	{
		return IsControlRigModeActive(ViewportClient);
	}

	return true;
}

bool FBlenderViewModeInputProcessor::IsTextInputFocused(FSlateApplication& SlateApp) const
{
	const TSharedPtr<SWidget> FocusedWidget = SlateApp.GetKeyboardFocusedWidget();
	if (!FocusedWidget.IsValid())
	{
		return false;
	}
	return BlenderViewModeInternal::IsTextWidgetType(FocusedWidget->GetType());
}

FEditorViewportClient* FBlenderViewModeInputProcessor::FindViewportUnderCursor(
	FSlateApplication& SlateApp,
	const FVector2D& ScreenPos,
	bool bRequireViewportSurface) const
{
	if (!GEditor)
	{
		return nullptr;
	}

	const FWidgetPath WidgetPath = SlateApp.LocateWindowUnderMouse(
		ScreenPos,
		SlateApp.GetInteractiveTopLevelWindows(),
		/*bIgnoreEnabledStatus=*/false);

	if (!WidgetPath.IsValid())
	{
		return nullptr;
	}

	// Ensure clicks on viewport toolbar buttons / combo menus / overlays are never intercepted
	if (bRequireViewportSurface)
	{
		const TSharedRef<SWidget> LeafWidget = WidgetPath.GetLastWidget();
		if (LeafWidget->GetType() != TEXT("SViewport"))
		{
			return nullptr;
		}
	}

	const TArray<FEditorViewportClient*>& AllClients = GEditor->GetAllViewportClients();
	for (FEditorViewportClient* VC : AllClients)
	{
		if (!IsEditorViewportValid(VC))
		{
			continue;
		}

		TSharedPtr<SEditorViewport> EditorViewport = VC->GetEditorViewportWidget();
		if (EditorViewport.IsValid() && WidgetPath.ContainsWidget(EditorViewport.Get()))
		{
			return VC;
		}
	}

	return nullptr;
}

FEditorViewportClient* FBlenderViewModeInputProcessor::FindActiveViewportForKeyboard(FSlateApplication& SlateApp) const
{
	// Prefer the viewport currently under the mouse cursor (standard Blender hover-focus ergonomics)
	if (FEditorViewportClient* HoveredVC = FindViewportUnderCursor(SlateApp, SlateApp.GetCursorPos(), /*bRequireViewportSurface=*/true))
	{
		return HoveredVC;
	}

	// Fallback: check if keyboard focus sits inside an SEditorViewport
	const TSharedPtr<SWidget> FocusedWidget = SlateApp.GetKeyboardFocusedWidget();
	if (FocusedWidget.IsValid() && GEditor)
	{
		FWidgetPath FocusedPath;
		if (SlateApp.FindPathToWidget(FocusedWidget.ToSharedRef(), FocusedPath))
		{
			for (FEditorViewportClient* VC : GEditor->GetAllViewportClients())
			{
				if (!IsEditorViewportValid(VC))
				{
					continue;
				}
				TSharedPtr<SEditorViewport> EditorViewport = VC->GetEditorViewportWidget();
				if (EditorViewport.IsValid() && FocusedPath.ContainsWidget(EditorViewport.Get()))
				{
					return VC;
				}
			}
		}
	}

	return nullptr;
}

bool FBlenderViewModeInputProcessor::ScreenToViewportPixel(
	FEditorViewportClient* VC,
	const FVector2D& ScreenPos,
	FVector2D& OutPixelPos) const
{
	if (!VC || !VC->Viewport)
	{
		return false;
	}
	FGeometry Geom;
	if (!BlenderViewModeInternal::GetRenderSurfaceGeometry(VC, Geom))
	{
		return false;
	}

	const FVector2D LocalSize = Geom.GetLocalSize();
	const FIntPoint ViewportSize = VC->Viewport->GetSizeXY();
	if (LocalSize.X <= KINDA_SMALL_NUMBER || LocalSize.Y <= KINDA_SMALL_NUMBER || ViewportSize.X <= 0 || ViewportSize.Y <= 0)
	{
		return false;
	}

	const FVector2D LocalPos = Geom.AbsoluteToLocal(ScreenPos);
	OutPixelPos.X = LocalPos.X * (static_cast<double>(ViewportSize.X) / LocalSize.X);
	OutPixelPos.Y = LocalPos.Y * (static_cast<double>(ViewportSize.Y) / LocalSize.Y);
	return true;
}

bool FBlenderViewModeInputProcessor::DeprojectViewportPixel(
	FEditorViewportClient* VC,
	const FVector2D& PixelPos,
	FVector& OutOrigin,
	FVector& OutDir) const
{
	if (!VC || !VC->Viewport || !VC->GetScene())
	{
		return false;
	}

	FSceneViewFamilyContext ViewFamily(FSceneViewFamily::ConstructionValues(
		VC->Viewport,
		VC->GetScene(),
		VC->EngineShowFlags));

	FSceneView* SceneView = VC->CalcSceneView(&ViewFamily);
	if (!SceneView)
	{
		return false;
	}

	SceneView->DeprojectFVector2D(PixelPos, OutOrigin, OutDir);
	OutDir.Normalize();
	return !OutDir.IsNearlyZero();
}

bool FBlenderViewModeInputProcessor::ProjectWorldToOverlayLocal(
	FEditorViewportClient* VC,
	const FVector& WorldPos,
	FVector2D& OutLocalPos) const
{
	if (!VC || !VC->Viewport || !VC->GetScene())
	{
		return false;
	}
	FGeometry Geom;
	if (!BlenderViewModeInternal::GetRenderSurfaceGeometry(VC, Geom))
	{
		return false;
	}

	const FVector2D LocalSize = Geom.GetLocalSize();
	const FIntPoint ViewportSize = VC->Viewport->GetSizeXY();
	if (LocalSize.X <= KINDA_SMALL_NUMBER || LocalSize.Y <= KINDA_SMALL_NUMBER || ViewportSize.X <= 0 || ViewportSize.Y <= 0)
	{
		return false;
	}

	FSceneViewFamilyContext ViewFamily(FSceneViewFamily::ConstructionValues(
		VC->Viewport,
		VC->GetScene(),
		VC->EngineShowFlags));

	FSceneView* SceneView = VC->CalcSceneView(&ViewFamily);
	if (!SceneView)
	{
		return false;
	}

	FVector2D PixelPos;
	if (!SceneView->WorldToPixel(WorldPos, PixelPos))
	{
		return false;
	}

	OutLocalPos.X = PixelPos.X * (LocalSize.X / static_cast<double>(ViewportSize.X));
	OutLocalPos.Y = PixelPos.Y * (LocalSize.Y / static_cast<double>(ViewportSize.Y));
	return true;
}

FVector FBlenderViewModeInputProcessor::ResolveAutoDepthPivot(FEditorViewportClient* VC, const FVector2D& ScreenPos) const
{
	const UBlenderViewModeSettings* Settings = GetDefault<UBlenderViewModeSettings>();
	const FVector ViewLoc = VC->GetViewLocation();
	const FVector ViewForward = VC->GetViewRotation().Vector();

	if (Settings && Settings->bAutoDepth)
	{
		FVector2D PixelPos;
		FVector RayOrigin, RayDir;
		if (ScreenToViewportPixel(VC, ScreenPos, PixelPos) && DeprojectViewportPixel(VC, PixelPos, RayOrigin, RayDir))
		{
			if (UWorld* World = VC->GetWorld())
			{
				FHitResult Hit;
				FCollisionQueryParams Params(SCENE_QUERY_STAT(BlenderAutoDepth), /*bTraceComplex=*/true);
				const double TraceDist = 100000.0;
				if (World->LineTraceSingleByChannel(Hit, RayOrigin, RayOrigin + RayDir * TraceDist, ECC_Visibility, Params))
				{
					return Hit.ImpactPoint;
				}
			}
		}
	}

	// Fallback 1: Current widget / selection pivot if in front of camera
	const FVector WidgetLoc = VC->GetWidgetLocation();
	if (!WidgetLoc.IsNearlyZero())
	{
		const double ForwardDist = FVector::DotProduct(WidgetLoc - ViewLoc, ViewForward);
		if (ForwardDist > 10.0 && ForwardDist < 50000.0)
		{
			return WidgetLoc;
		}
	}

	// Fallback 2: Viewport LookAt if valid and in front of camera
	const FVector LookAt = VC->GetLookAtLocation();
	const double LookDist = FVector::DotProduct(LookAt - ViewLoc, ViewForward);
	if (LookDist > 10.0 && LookDist < 50000.0)
	{
		return LookAt;
	}

	return ViewLoc + ViewForward * 300.0;
}

// ============================================================================
// Navigation
// ============================================================================

EBlenderNavMode FBlenderViewModeInputProcessor::DetermineNavMode(const FPointerEvent& MouseEvent, bool bFromButtonDown) const
{
	const UBlenderViewModeSettings* Settings = GetDefault<UBlenderViewModeSettings>();
	if (!Settings || !Settings->bEnableBlenderNavigation)
	{
		return EBlenderNavMode::None;
	}

	const bool bAlt = MouseEvent.IsAltDown();
	const bool bShift = MouseEvent.IsShiftDown();
	const bool bCtrl = MouseEvent.IsControlDown();

	const bool bIsLMB = bFromButtonDown
		? (MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton)
		: MouseEvent.IsMouseButtonDown(EKeys::LeftMouseButton);
	const bool bIsMMB = bFromButtonDown
		? (MouseEvent.GetEffectingButton() == EKeys::MiddleMouseButton)
		: MouseEvent.IsMouseButtonDown(EKeys::MiddleMouseButton);

	// 1. Emulate 3-Button Mouse (Alt + LMB):
	//    Alt+LMB -> Orbit | Alt+Shift+LMB -> Pan | Alt+Ctrl+LMB -> Zoom
	if (Settings->bEmulate3ButtonMouseWithAlt && bAlt && bIsLMB)
	{
		if (bCtrl && !bShift)
		{
			return EBlenderNavMode::Zoom;
		}
		if (bShift && !bCtrl)
		{
			return EBlenderNavMode::Pan;
		}
		if (!bShift && !bCtrl)
		{
			return EBlenderNavMode::Orbit;
		}
		// Alt+Ctrl+Shift+LMB -> Zoom/Dolly
		return EBlenderNavMode::Zoom;
	}

	// 2. Native Middle Mouse navigation:
	//    MMB -> Orbit | Shift+MMB -> Pan | Ctrl+MMB -> Zoom
	if (Settings->bEnableMiddleMouseNavigation && bIsMMB && !bAlt)
	{
		if (bCtrl && !bShift)
		{
			return EBlenderNavMode::Zoom;
		}
		if (bShift && !bCtrl)
		{
			return EBlenderNavMode::Pan;
		}
		if (!bShift && !bCtrl)
		{
			return EBlenderNavMode::Orbit;
		}
		return EBlenderNavMode::Zoom;
	}

	return EBlenderNavMode::None;
}

void FBlenderViewModeInputProcessor::BeginNavigation(
	FEditorViewportClient* VC,
	EBlenderNavMode Mode,
	const FPointerEvent& MouseEvent)
{
	ActiveNavMode = Mode;
	NavMouseButton = MouseEvent.GetEffectingButton();
	NavViewportClient = VC;
	NavLastMouseScreen = MouseEvent.GetScreenSpacePosition();

	// Disable UE's internal orbit matrix so direct ViewLocation/ViewRotation updates stay clean
	VC->ToggleOrbitCamera(false);

	NavPivot = ResolveAutoDepthPivot(VC, NavLastMouseScreen);
	NavInitialViewLoc = VC->GetViewLocation();
	NavInitialViewRot = VC->GetViewRotation();
	NavInitialLookAt = VC->GetLookAtLocation();
	NavInitialOrthoZoom = VC->GetOrthoZoom();
	NavAccumYawDeg = 0.0;
	NavAccumPitchDeg = 0.0;
	NavAccumZoomDelta = 0.0;
}

void FBlenderViewModeInputProcessor::UpdateNavigation(const FPointerEvent& MouseEvent)
{
	if (!IsEditorViewportValid(NavViewportClient))
	{
		EndNavigation();
		return;
	}

	const UBlenderViewModeSettings* Settings = GetDefault<UBlenderViewModeSettings>();
	if (!Settings)
	{
		return;
	}

	// Support switching Orbit <-> Pan <-> Zoom smoothly mid-drag if Shift/Ctrl changes
	const EBlenderNavMode DesiredMode = DetermineNavMode(MouseEvent, /*bFromButtonDown=*/false);
	if (DesiredMode != EBlenderNavMode::None && DesiredMode != ActiveNavMode)
	{
		ActiveNavMode = DesiredMode;
		NavInitialViewLoc = NavViewportClient->GetViewLocation();
		NavInitialViewRot = NavViewportClient->GetViewRotation();
		NavInitialLookAt = NavViewportClient->GetLookAtLocation();
		NavInitialOrthoZoom = NavViewportClient->GetOrthoZoom();
		NavAccumYawDeg = 0.0;
		NavAccumPitchDeg = 0.0;
		NavAccumZoomDelta = 0.0;
	}

	const FVector2D CurScreen = MouseEvent.GetScreenSpacePosition();
	FVector2D Delta = CurScreen - NavLastMouseScreen;
	NavLastMouseScreen = CurScreen;
	if (Delta.IsNearlyZero())
	{
		Delta = MouseEvent.GetCursorDelta();
	}
	if (Delta.IsNearlyZero())
	{
		return;
	}

	FEditorViewportClient* VC = NavViewportClient;
	const bool bPerspective = VC->IsPerspective();

	if (ActiveNavMode == EBlenderNavMode::Orbit && bPerspective)
	{
		const double SignX = Settings->bInvertOrbitX ? -1.0 : 1.0;
		const double SignY = Settings->bInvertOrbitY ? -1.0 : 1.0;
		NavAccumYawDeg += Delta.X * static_cast<double>(Settings->OrbitSensitivity) * SignX;
		NavAccumPitchDeg -= Delta.Y * static_cast<double>(Settings->OrbitSensitivity) * SignY;

		const double NewPitch = FMath::Clamp(static_cast<double>(NavInitialViewRot.Pitch) + NavAccumPitchDeg, -89.0, 89.0);
		const double ClampedPitchDelta = NewPitch - static_cast<double>(NavInitialViewRot.Pitch);
		const double NewYaw = FRotator::NormalizeAxis(static_cast<double>(NavInitialViewRot.Yaw) + NavAccumYawDeg);

		// Turntable rotation around World Z, then Pitch around yaw-rotated horizontal Right axis (zero Roll)
		const FQuat QYaw(FVector::UpVector, FMath::DegreesToRadians(NavAccumYawDeg));
		const FVector InitialFlatRight = FRotationMatrix(FRotator(0.0, NavInitialViewRot.Yaw, 0.0)).GetScaledAxis(EAxis::Y);
		const FVector RotatedRight = QYaw.RotateVector(InitialFlatRight);
		const FQuat QPitch(RotatedRight, FMath::DegreesToRadians(-ClampedPitchDelta));
		const FQuat QTotal = QPitch * QYaw;

		const FVector NewLoc = NavPivot + QTotal.RotateVector(NavInitialViewLoc - NavPivot);
		const FVector NewLookAt = NavPivot + QTotal.RotateVector(NavInitialLookAt - NavPivot);

		VC->SetViewLocation(NewLoc);
		VC->SetViewRotation(FRotator(NewPitch, NewYaw, 0.0));
		VC->SetLookAtLocation(NewLookAt);
		VC->Invalidate(false, false);
	}
	else if (ActiveNavMode == EBlenderNavMode::Pan || (ActiveNavMode == EBlenderNavMode::Orbit && !bPerspective))
	{
		const FRotationMatrix ViewMat(VC->GetViewRotation());
		const FVector Right = ViewMat.GetScaledAxis(EAxis::Y);
		const FVector Up = ViewMat.GetScaledAxis(EAxis::Z);
		const FVector Forward = ViewMat.GetScaledAxis(EAxis::X);

		double WorldPerPixel = 1.0;
		if (bPerspective)
		{
			const FIntPoint ViewSize = VC->Viewport->GetSizeXY();
			const double Depth = FMath::Clamp(FVector::DotProduct(NavPivot - VC->GetViewLocation(), Forward), 30.0, 50000.0);
			const double FovRad = FMath::DegreesToRadians(FMath::Clamp(VC->ViewFOV, 10.0f, 170.0f));
			WorldPerPixel = (2.0 * Depth * FMath::Tan(FovRad * 0.5)) / FMath::Max(1.0, static_cast<double>(ViewSize.X));
		}
		else
		{
			WorldPerPixel = static_cast<double>(VC->GetOrthoUnitsPerPixel(VC->Viewport));
		}

		const FVector PanDelta = (-Right * Delta.X + Up * Delta.Y) * WorldPerPixel * static_cast<double>(Settings->PanSensitivity);
		VC->SetViewLocation(VC->GetViewLocation() + PanDelta);
		VC->SetLookAtLocation(VC->GetLookAtLocation() + PanDelta);
		NavPivot += PanDelta;
		VC->Invalidate(false, false);
	}
	else if (ActiveNavMode == EBlenderNavMode::Zoom)
	{
		// Blender Invert Mouse Zoom = true: drag DOWN (+Delta.Y) zooms IN (closer), drag UP (-Delta.Y) zooms OUT
		const double SignedDelta = Settings->bInvertMouseZoom ? Delta.Y : -Delta.Y;
		NavAccumZoomDelta += SignedDelta * static_cast<double>(Settings->DragZoomSensitivity);

		const double ScaleFactor = FMath::Exp(-NavAccumZoomDelta);
		if (bPerspective)
		{
			const FVector Offset0 = NavInitialViewLoc - NavPivot;
			const double Dist0 = FMath::Max(5.0, Offset0.Size());
			const FVector Dir = Offset0.IsNearlyZero() ? -NavInitialViewRot.Vector() : (Offset0 / Dist0);
			const double NewDist = FMath::Clamp(Dist0 * ScaleFactor, 5.0, 200000.0);

			VC->SetViewLocation(NavPivot + Dir * NewDist);
			VC->SetLookAtLocation(NavPivot);
		}
		else
		{
			const float NewOrthoZoom = FMath::Clamp(NavInitialOrthoZoom * static_cast<float>(ScaleFactor), 10.0f, 5000000.0f);
			VC->SetOrthoZoom(NewOrthoZoom);
		}
		VC->Invalidate(false, false);
	}
}

void FBlenderViewModeInputProcessor::EndNavigation()
{
	ActiveNavMode = EBlenderNavMode::None;
	NavMouseButton = EKeys::Invalid;
	NavViewportClient = nullptr;
}

void FBlenderViewModeInputProcessor::ApplyWheelZoom(FEditorViewportClient* VC, const FPointerEvent& WheelEvent)
{
	const UBlenderViewModeSettings* Settings = GetDefault<UBlenderViewModeSettings>();
	if (!Settings || !Settings->bEnableBlenderNavigation)
	{
		return;
	}

	const float RawWheel = WheelEvent.GetWheelDelta();
	if (FMath::IsNearlyZero(RawWheel))
	{
		return;
	}

	const double Direction = Settings->bInvertWheelZoom ? -RawWheel : RawWheel;
	const double Step = FMath::Clamp(static_cast<double>(Settings->WheelZoomStep), 0.02, 0.5);
	const double Factor = (Direction > 0.0) ? (1.0 - Step) : (1.0 / (1.0 - Step));

	VC->ToggleOrbitCamera(false);
	if (VC->IsPerspective())
	{
		const FVector Pivot = ResolveAutoDepthPivot(VC, WheelEvent.GetScreenSpacePosition());
		const FVector ViewLoc = VC->GetViewLocation();
		const FVector Offset = ViewLoc - Pivot;
		const double CurDist = FMath::Max(5.0, Offset.Size());
		const FVector Dir = Offset.IsNearlyZero() ? -VC->GetViewRotation().Vector() : (Offset / CurDist);
		const double NewDist = FMath::Clamp(CurDist * Factor, 5.0, 200000.0);

		VC->SetViewLocation(Pivot + Dir * NewDist);
		VC->SetLookAtLocation(Pivot);
	}
	else
	{
		const float NewOrthoZoom = FMath::Clamp(VC->GetOrthoZoom() * static_cast<float>(Factor), 10.0f, 5000000.0f);
		VC->SetOrthoZoom(NewOrthoZoom);
	}
	VC->Invalidate(false, false);
}

// ============================================================================
// Modal Transform (G / R / S)
// ============================================================================

bool FBlenderViewModeInputProcessor::BeginModalTransform(
	FEditorViewportClient* VC,
	EBlenderTransformMode Mode,
	const FVector2D& CursorScreenPos)
{
	if (!IsEditorViewportValid(VC) || Mode == EBlenderTransformMode::None)
	{
		return false;
	}

	ControlSnapshots.Reset();
	ActorSnapshots.Reset();
	ComponentSnapshots.Reset();
	ControlRigScopes.Reset();
	TransformControlRigMode = nullptr;

	// Priority 1: Active Control Rig EditMode (Animation Mode)
	FControlRigEditMode* ControlRigEditMode = nullptr;
	if (IsControlRigModeActive(VC, &ControlRigEditMode) && ControlRigEditMode)
	{
		const TArray<UControlRig*> ActiveRigs = ControlRigEditMode->GetControlRigsArray(/*bIsVisible=*/true);
		for (UControlRig* Rig : ActiveRigs)
		{
			if (!Rig || !Rig->GetHierarchy())
			{
				continue;
			}

			const TArray<FRigElementKey> SelectedKeys = Rig->GetHierarchy()->GetSelectedKeys(ERigElementType::Control);
			TArray<FRigElementKey> SelectedControlKeys;
			const FTransform ComponentTransform = BlenderViewModeInternal::GetRigHostingWorldTransform(Rig);

			for (const FRigElementKey& Key : SelectedKeys)
			{
				const FRigControlElement* ControlElem = Rig->FindControl(Key.Name);
				if (!ControlElem)
				{
					continue;
				}

				FControlSnapshot Snap;
				Snap.Rig = Rig;
				Snap.Key = Key;
				Snap.ComponentTransform = ComponentTransform;
				Snap.InitialLocalTransform = Rig->GetControlLocalTransform(Key.Name);
				Snap.InitialRigGlobalTransform = Rig->GetControlGlobalTransform(Key.Name);
				Snap.InitialWorldTransform = Snap.InitialRigGlobalTransform * ComponentTransform;
				Snap.InitialEulerAngles = Rig->GetControlSpecifiedEulerAngle(ControlElem);
				Snap.ControlType = BlenderViewModeInternal::GetControlTypeCompat(Rig->GetHierarchy(), ControlElem);

				ControlSnapshots.Add(MoveTemp(Snap));
				SelectedControlKeys.Add(Key);
			}

			if (!SelectedControlKeys.IsEmpty())
			{
				ControlRigScopes.Add(MakeUnique<FControlRigInteractionScope>(Rig, SelectedControlKeys));
			}
		}

		if (!ControlSnapshots.IsEmpty())
		{
			TransformControlRigMode = ControlRigEditMode;
		}
	}

	// Priority 2: Selected Components / Actors in Level Editor
	if (ControlSnapshots.IsEmpty() && GEditor)
	{
		if (USelection* CompSelection = GEditor->GetSelectedComponents())
		{
			for (FSelectionIterator It(*CompSelection); It; ++It)
			{
				if (USceneComponent* Comp = Cast<USceneComponent>(*It))
				{
					FComponentSnapshot Snap;
					Snap.Component = Comp;
					Snap.InitialWorldTransform = Comp->GetComponentTransform();
					ComponentSnapshots.Add(MoveTemp(Snap));
				}
			}
		}

		if (ComponentSnapshots.IsEmpty())
		{
			if (USelection* ActorSelection = GEditor->GetSelectedActors())
			{
				for (FSelectionIterator It(*ActorSelection); It; ++It)
				{
					if (AActor* Actor = Cast<AActor>(*It))
					{
						if (Actor->GetRootComponent())
						{
							FActorSnapshot Snap;
							Snap.Actor = Actor;
							Snap.InitialWorldTransform = Actor->GetActorTransform();
							ActorSnapshots.Add(MoveTemp(Snap));
						}
					}
				}
			}
		}
	}

	if (ControlSnapshots.IsEmpty() && ComponentSnapshots.IsEmpty() && ActorSnapshots.IsEmpty())
	{
		ControlRigScopes.Reset();
		return false;
	}

	// Compute shared Pivot and Local coordinate basis
	FVector PivotSum = FVector::ZeroVector;
	int32 PivotCount = 0;
	LocalBasisWorld = FQuat::Identity;

	if (!ControlSnapshots.IsEmpty())
	{
		LocalBasisWorld = ControlSnapshots[0].InitialWorldTransform.GetRotation();
		for (const FControlSnapshot& Snap : ControlSnapshots)
		{
			PivotSum += Snap.InitialWorldTransform.GetLocation();
			++PivotCount;
		}
	}
	else if (!ComponentSnapshots.IsEmpty())
	{
		LocalBasisWorld = ComponentSnapshots[0].InitialWorldTransform.GetRotation();
		for (const FComponentSnapshot& Snap : ComponentSnapshots)
		{
			PivotSum += Snap.InitialWorldTransform.GetLocation();
			++PivotCount;
		}
	}
	else
	{
		LocalBasisWorld = ActorSnapshots[0].InitialWorldTransform.GetRotation();
		for (const FActorSnapshot& Snap : ActorSnapshots)
		{
			PivotSum += Snap.InitialWorldTransform.GetLocation();
			++PivotCount;
		}
	}

	PivotWorld = (PivotCount > 0) ? (PivotSum / static_cast<double>(PivotCount)) : VC->GetWidgetLocation();

	// Open a single cancellable Undo transaction
	FText TransactionLabel = LOCTEXT("BlenderMoveTransaction", "Blender Move");
	if (Mode == EBlenderTransformMode::Rotate)
	{
		TransactionLabel = LOCTEXT("BlenderRotateTransaction", "Blender Rotate");
	}
	else if (Mode == EBlenderTransformMode::Scale)
	{
		TransactionLabel = LOCTEXT("BlenderScaleTransaction", "Blender Scale");
	}
	ActiveTransactionIndex = GEditor->BeginTransaction(TransactionLabel);

	// Mark targets modified for Undo recording
	for (const FControlSnapshot& Snap : ControlSnapshots)
	{
		if (UControlRig* Rig = Snap.Rig.Get())
		{
			Rig->Modify();
			if (URigHierarchy* Hierarchy = Rig->GetHierarchy())
			{
				Hierarchy->Modify();
			}
		}
	}
	for (const FComponentSnapshot& Snap : ComponentSnapshots)
	{
		if (USceneComponent* Comp = Snap.Component.Get())
		{
			Comp->Modify();
		}
	}
	for (const FActorSnapshot& Snap : ActorSnapshots)
	{
		if (AActor* Actor = Snap.Actor.Get())
		{
			Actor->Modify();
			if (USceneComponent* Root = Actor->GetRootComponent())
			{
				Root->Modify();
			}
		}
	}

	TransformMode = Mode;
	AxisConstraint = EBlenderAxisConstraint::None;
	ConstraintSpace = EBlenderConstraintSpace::Global;
	TransformViewportClient = VC;
	NumericInput.Reset();
	BlenderViewModeInternal::GMouseDirState.Reset();
	BlenderViewModeInternal::GMmbAxisPickState.Reset();
	LastDisplayedScalar = 0.0;
	LastDisplayedVector = FVector::ZeroVector;

	bPickingSnapBase = false;
	bHasCustomSnapBase = false;
	HoverSnapBaseWorld = PivotWorld;
	HoverSnapBaseKind = EBlenderSnapKind::None;
	SnapBaseWorld = PivotWorld;
	SnapBaseKind = EBlenderSnapKind::None;
	bHasActiveSnapTarget = false;
	ActiveSnapTargetWorld = FVector::ZeroVector;
	ActiveSnapTargetKind = EBlenderSnapKind::None;
	bCtrlHeldDuringTransform = false;

	TransformLastScreenPos = CursorScreenPos;
	ScreenToViewportPixel(VC, CursorScreenPos, TransformStartPixel);
	TransformEffectivePixel = TransformStartPixel;

	RefreshPivotPixelBaseline(VC, TransformStartPixel);

	AttachOverlay(VC);
	RefreshOverlay();
	return true;
}

void FBlenderViewModeInputProcessor::RefreshPivotPixelBaseline(FEditorViewportClient* VC, const FVector2D& CursorPixelPos)
{
	FVector2D PivotLocal;
	PivotPixel = CursorPixelPos;
	FGeometry SurfaceGeom;
	if (VC && VC->Viewport && ProjectWorldToOverlayLocal(VC, PivotWorld, PivotLocal) &&
		BlenderViewModeInternal::GetRenderSurfaceGeometry(VC, SurfaceGeom))
	{
		const FVector2D LocalSize = SurfaceGeom.GetLocalSize();
		const FIntPoint ViewportSize = VC->Viewport->GetSizeXY();
		if (LocalSize.X > KINDA_SMALL_NUMBER && LocalSize.Y > KINDA_SMALL_NUMBER)
		{
			PivotPixel.X = PivotLocal.X * (static_cast<double>(ViewportSize.X) / LocalSize.X);
			PivotPixel.Y = PivotLocal.Y * (static_cast<double>(ViewportSize.Y) / LocalSize.Y);
		}
	}

	const FVector2D StartVec = CursorPixelPos - PivotPixel;
	LastCursorAngleRad = FMath::Atan2(StartVec.Y, StartVec.X);
	AccumulatedAngleRad = 0.0;
	StartScaleDist = FMath::Max(25.0, StartVec.Size());
	AccumulatedScaleDist = StartScaleDist;
}

void FBlenderViewModeInputProcessor::RestoreTargetsToInitialPoseForPreview()
{
	if (!ControlSnapshots.IsEmpty())
	{
		TSet<UControlRig*> DirtyRigs;
		const FRigControlModifiedContext PreviewContext(EControlRigSetKey::Never);
		for (const FControlSnapshot& Snap : ControlSnapshots)
		{
			if (UControlRig* Rig = Snap.Rig.Get())
			{
				Rig->SetControlLocalTransform(
					Snap.Key.Name,
					Snap.InitialLocalTransform,
					/*bNotify=*/true,
					PreviewContext,
					/*bSetupUndo=*/false,
					/*bFixEulerFlips=*/true);
				DirtyRigs.Add(Rig);
			}
		}
		for (UControlRig* Rig : DirtyRigs)
		{
			Rig->Evaluate_AnyThread();
		}
	}

	for (const FComponentSnapshot& Snap : ComponentSnapshots)
	{
		if (USceneComponent* Comp = Snap.Component.Get())
		{
			Comp->SetWorldTransform(Snap.InitialWorldTransform);
		}
	}

	for (const FActorSnapshot& Snap : ActorSnapshots)
	{
		if (AActor* Actor = Snap.Actor.Get())
		{
			Actor->SetActorTransform(Snap.InitialWorldTransform, /*bSweep=*/false, nullptr, ETeleportType::TeleportPhysics);
		}
	}

	if (IsEditorViewportValid(TransformViewportClient))
	{
		TransformViewportClient->Invalidate(false, false);
	}
}

const FBlenderViewModeInputProcessor::FCachedMeshSnapGeometry* FBlenderViewModeInputProcessor::GetOrBuildMeshSnapGeometry(UStaticMesh* StaticMesh) const
{
	if (!StaticMesh || !StaticMesh->GetRenderData() || StaticMesh->GetRenderData()->LODResources.IsEmpty())
	{
		return nullptr;
	}

	if (const FCachedMeshSnapGeometry* Found = MeshSnapCache.Find(StaticMesh))
	{
		return Found;
	}

	// Keep cache bounded
	if (MeshSnapCache.Num() >= 64)
	{
		MeshSnapCache.Reset();
	}

	const TIndirectArray<FStaticMeshLODResources>& LODs = StaticMesh->GetRenderData()->LODResources;
	int32 ChosenLODIdx = 0;
	constexpr int32 MaxTrianglesToExtract = 25000;
	if (LODs[0].GetNumTriangles() > MaxTrianglesToExtract)
	{
		for (int32 i = 1; i < LODs.Num(); ++i)
		{
			ChosenLODIdx = i;
			if (LODs[i].GetNumTriangles() <= MaxTrianglesToExtract)
			{
				break;
			}
		}
	}

	const FStaticMeshLODResources& LOD = LODs[ChosenLODIdx];
	const FPositionVertexBuffer& PosBuffer = LOD.VertexBuffers.PositionVertexBuffer;
	const uint32 NumRawVerts = PosBuffer.GetNumVertices();
	if (NumRawVerts == 0)
	{
		return nullptr;
	}

	FCachedMeshSnapGeometry Geom;
	TMap<FIntVector, int32> QuantizedToUnique;
	QuantizedToUnique.Reserve(NumRawVerts);
	TArray<int32> RawToUnique;
	RawToUnique.SetNumUninitialized(NumRawVerts);

	for (uint32 v = 0; v < NumRawVerts; ++v)
	{
		const FVector3f P = PosBuffer.VertexPosition(v);
		const FIntVector Key(
			FMath::RoundToInt(P.X * 100.0f),
			FMath::RoundToInt(P.Y * 100.0f),
			FMath::RoundToInt(P.Z * 100.0f));
		if (const int32* Existing = QuantizedToUnique.Find(Key))
		{
			RawToUnique[v] = *Existing;
		}
		else
		{
			const int32 NewIdx = Geom.UniqueVertices.Add(P);
			QuantizedToUnique.Add(Key, NewIdx);
			RawToUnique[v] = NewIdx;
		}
	}

	// Extract real edges from index buffer, filtering out internal coplanar quad diagonals
	const FIndexArrayView Indices = LOD.IndexBuffer.GetArrayView();
	const int32 NumTris = Indices.Num() / 3;

	struct FEdgeAccum
	{
		FVector3f FirstNormal = FVector3f::ZeroVector;
		int32 Count = 0;
		bool bCoplanarDiagonal = false;
	};
	TMap<uint64, FEdgeAccum> EdgeMap;
	EdgeMap.Reserve(NumTris * 2);

	auto MakeEdgeKey = [](int32 A, int32 B) -> uint64
	{
		const uint32 Lo = static_cast<uint32>(FMath::Min(A, B));
		const uint32 Hi = static_cast<uint32>(FMath::Max(A, B));
		return (static_cast<uint64>(Lo) << 32) | static_cast<uint64>(Hi);
	};

	for (int32 t = 0; t < NumTris; ++t)
	{
		const uint32 r0 = Indices[t * 3 + 0];
		const uint32 r1 = Indices[t * 3 + 1];
		const uint32 r2 = Indices[t * 3 + 2];
		if (r0 >= NumRawVerts || r1 >= NumRawVerts || r2 >= NumRawVerts)
		{
			continue;
		}
		const int32 u0 = RawToUnique[r0];
		const int32 u1 = RawToUnique[r1];
		const int32 u2 = RawToUnique[r2];
		if (u0 == u1 || u1 == u2 || u2 == u0)
		{
			continue;
		}

		const FVector3f& P0 = Geom.UniqueVertices[u0];
		const FVector3f& P1 = Geom.UniqueVertices[u1];
		const FVector3f& P2 = Geom.UniqueVertices[u2];
		const FVector3f TriNormal = FVector3f::CrossProduct(P1 - P0, P2 - P0).GetSafeNormal();

		const int32 Pairs[3][2] = { { u0, u1 }, { u1, u2 }, { u2, u0 } };
		for (int32 e = 0; e < 3; ++e)
		{
			const uint64 Key = MakeEdgeKey(Pairs[e][0], Pairs[e][1]);
			FEdgeAccum& Acc = EdgeMap.FindOrAdd(Key);
			if (Acc.Count == 0)
			{
				Acc.FirstNormal = TriNormal;
				Acc.Count = 1;
			}
			else if (Acc.Count == 1)
			{
				Acc.Count = 2;
				// Two triangles sharing an edge with essentially identical normals -> flat quad diagonal
				Acc.bCoplanarDiagonal = (FVector3f::DotProduct(Acc.FirstNormal, TriNormal) > 0.999f);
			}
			else
			{
				++Acc.Count;
				Acc.bCoplanarDiagonal = false;
			}
		}
	}

	Geom.SharpEdges.Reserve(EdgeMap.Num());
	for (const TPair<uint64, FEdgeAccum>& Pair : EdgeMap)
	{
		if (!Pair.Value.bCoplanarDiagonal)
		{
			const int32 A = static_cast<int32>(Pair.Key >> 32);
			const int32 B = static_cast<int32>(Pair.Key & 0xFFFFFFFFull);
			Geom.SharpEdges.Emplace(A, B);
		}
	}

	return &MeshSnapCache.Add(StaticMesh, MoveTemp(Geom));
}

bool FBlenderViewModeInputProcessor::ProbeSnapPoint(
	FEditorViewportClient* VC,
	const FVector2D& ScreenPos,
	bool bIgnoreDraggedTargets,
	FVector& OutWorldPos,
	EBlenderSnapKind& OutKind) const
{
	OutKind = EBlenderSnapKind::None;
	if (!IsEditorViewportValid(VC) || !VC->GetScene())
	{
		return false;
	}

	const UBlenderViewModeSettings* Settings = GetDefault<UBlenderViewModeSettings>();
	const double SnapRadiusLocal = Settings ? static_cast<double>(Settings->SnapVertexPixelRadius) : 24.0;
	const bool bWantVertex = !Settings || Settings->bSnapToVertex;
	const bool bWantEdge = !Settings || Settings->bSnapToEdge;
	const bool bWantEdgeCenter = !Settings || Settings->bSnapToEdgeCenter;
	const bool bWantFace = !Settings || Settings->bSnapToFace;
	const bool bWantControl = !Settings || Settings->bSnapToControlRig;

	FVector2D PixelPos;
	if (!ScreenToViewportPixel(VC, ScreenPos, PixelPos))
	{
		return false;
	}

	FGeometry HostGeom;
	if (!BlenderViewModeInternal::GetRenderSurfaceGeometry(VC, HostGeom))
	{
		return false;
	}
	const FVector2D LocalSize = HostGeom.GetLocalSize();
	const FIntPoint ViewportSize = VC->Viewport->GetSizeXY();
	if (LocalSize.X <= KINDA_SMALL_NUMBER || LocalSize.Y <= KINDA_SMALL_NUMBER || ViewportSize.X <= 0 || ViewportSize.Y <= 0)
	{
		return false;
	}
	const FVector2D PixelToLocal(LocalSize.X / static_cast<double>(ViewportSize.X), LocalSize.Y / static_cast<double>(ViewportSize.Y));
	const FVector2D CursorLocal = HostGeom.AbsoluteToLocal(ScreenPos);

	// Compute FSceneView ONCE for all projections in this probe (fast & consistent)
	FSceneViewFamilyContext ViewFamily(FSceneViewFamily::ConstructionValues(
		VC->Viewport,
		VC->GetScene(),
		VC->EngineShowFlags));
	FSceneView* SceneView = VC->CalcSceneView(&ViewFamily);
	if (!SceneView)
	{
		return false;
	}

	const FVector ViewLoc = VC->GetViewLocation();
	const FVector ViewForward = VC->GetViewRotation().Vector();
	const bool bPerspective = VC->IsPerspective();

	auto ProjectLocal = [&](const FVector& WorldPos, FVector2D& OutLocal, double& OutDepth) -> bool
	{
		OutDepth = FVector::DotProduct(WorldPos - ViewLoc, ViewForward);
		if (bPerspective && OutDepth < 1.0)
		{
			return false;
		}
		FVector2D Px;
		if (!SceneView->WorldToPixel(WorldPos, Px))
		{
			return false;
		}
		OutLocal.X = Px.X * PixelToLocal.X;
		OutLocal.Y = Px.Y * PixelToLocal.Y;
		return true;
	};

	FVector RayOrigin = FVector::ZeroVector;
	FVector RayDir = FVector::ForwardVector;
	SceneView->DeprojectFVector2D(PixelPos, RayOrigin, RayDir);
	RayDir.Normalize();

	// Collect actors to ignore when probing a Move snap destination (prevents self-snapping)
	TSet<TWeakObjectPtr<AActor>> ActorsToIgnore;
	TSet<FRigElementKey> IgnoredControls;
	if (bIgnoreDraggedTargets)
	{
		auto AddActorHierarchy = [&ActorsToIgnore](AActor* RootActor)
		{
			if (!RootActor)
			{
				return;
			}
			ActorsToIgnore.Add(RootActor);
			TArray<AActor*> AttachedActors;
			RootActor->GetAttachedActors(AttachedActors, /*bResetArray=*/false, /*bRecursivelyIncludeAttachedActors=*/true);
			for (AActor* Child : AttachedActors)
			{
				if (Child)
				{
					ActorsToIgnore.Add(Child);
				}
			}
		};

		for (const FActorSnapshot& Snap : ActorSnapshots)
		{
			AddActorHierarchy(Snap.Actor.Get());
		}
		for (const FComponentSnapshot& Snap : ComponentSnapshots)
		{
			if (USceneComponent* Comp = Snap.Component.Get())
			{
				AddActorHierarchy(Comp->GetOwner());
			}
		}
		for (const FControlSnapshot& Snap : ControlSnapshots)
		{
			IgnoredControls.Add(Snap.Key);
		}
	}

	// 1. Complex visibility ray trace under cursor
	FHitResult SurfaceHit;
	bool bHasSurfaceHit = false;
	double SurfaceHitDepth = TNumericLimits<double>::Max();
	if (UWorld* World = VC->GetWorld())
	{
		FCollisionQueryParams Params(SCENE_QUERY_STAT(BlenderSnapBase), /*bTraceComplex=*/true);
		for (const TWeakObjectPtr<AActor>& IgnoredActor : ActorsToIgnore)
		{
			if (AActor* Actor = IgnoredActor.Get())
			{
				Params.AddIgnoredActor(Actor);
			}
		}
		bHasSurfaceHit = World->LineTraceSingleByChannel(
			SurfaceHit,
			RayOrigin,
			RayOrigin + RayDir * 100000.0,
			ECC_Visibility,
			Params);
		if (bHasSurfaceHit)
		{
			SurfaceHitDepth = FVector::DotProduct(SurfaceHit.ImpactPoint - ViewLoc, ViewForward);
		}
	}

	// 2. Gather candidate StaticMeshComponents (hit mesh + selected meshes when picking base + HitProxy actor)
	TArray<const UStaticMeshComponent*> CandidateSMCs;
	auto AddActorSMCs = [&](const AActor* Actor)
	{
		if (!Actor || Actor->IsHiddenEd() || (bIgnoreDraggedTargets && ActorsToIgnore.Contains(const_cast<AActor*>(Actor))))
		{
			return;
		}
		TInlineComponentArray<UStaticMeshComponent*> SMCs(Actor);
		for (const UStaticMeshComponent* SMC : SMCs)
		{
			if (SMC && SMC->IsVisible() && SMC->GetStaticMesh())
			{
				CandidateSMCs.AddUnique(SMC);
			}
		}
	};

	if (bHasSurfaceHit)
	{
		if (const UStaticMeshComponent* HitSMC = Cast<UStaticMeshComponent>(SurfaceHit.GetComponent()))
		{
			if (HitSMC->GetStaticMesh())
			{
				CandidateSMCs.AddUnique(HitSMC);
			}
		}
		AddActorSMCs(SurfaceHit.GetActor());
	}

	// When picking Base: always include the transforming selection's StaticMeshes so silhouette corners snap even slightly outside the mesh!
	if (!bIgnoreDraggedTargets)
	{
		for (const FActorSnapshot& Snap : ActorSnapshots)
		{
			AddActorSMCs(Snap.Actor.Get());
		}
		for (const FComponentSnapshot& Snap : ComponentSnapshots)
		{
			if (const UStaticMeshComponent* SMC = Cast<UStaticMeshComponent>(Snap.Component.Get()))
			{
				if (SMC->GetStaticMesh())
				{
					CandidateSMCs.AddUnique(SMC);
				}
			}
		}
	}

	// Also check HitProxy under cursor (catches actors without visibility collision or near silhouettes)
	if (HHitProxy* HitProxy = VC->Viewport->GetHitProxy(FMath::RoundToInt(PixelPos.X), FMath::RoundToInt(PixelPos.Y)))
	{
		if (HitProxy->IsA(HActor::StaticGetType()))
		{
			const HActor* ActorProxy = static_cast<const HActor*>(HitProxy);
			AddActorSMCs(ActorProxy->Actor);
		}
	}

	// 3. Evaluate Vertex / Edge Center / Edge across all candidate StaticMeshes
	bool bFoundVert = false;
	double BestVertScore = SnapRadiusLocal;
	FVector BestVertWorld = FVector::ZeroVector;

	bool bFoundMid = false;
	double BestMidScore = SnapRadiusLocal * 0.90;
	FVector BestMidWorld = FVector::ZeroVector;

	bool bFoundEdge = false;
	double BestEdgeScore = FMath::Min(15.0, SnapRadiusLocal * 0.65);
	FVector BestEdgeWorld = FVector::ZeroVector;

	if (bWantVertex || bWantEdgeCenter || bWantEdge)
	{
		for (const UStaticMeshComponent* SMC : CandidateSMCs)
		{
			const FCachedMeshSnapGeometry* Geom = GetOrBuildMeshSnapGeometry(SMC->GetStaticMesh());
			if (!Geom)
			{
				continue;
			}

			const FTransform& CompToWorld = SMC->GetComponentTransform();
			const int32 NumVerts = Geom->UniqueVertices.Num();

			TArray<FVector> WorldVerts;
			TArray<FVector2D> LocalVerts;
			TArray<double> DepthVerts;
			TArray<uint8> ValidVerts;
			WorldVerts.SetNumUninitialized(NumVerts);
			LocalVerts.SetNumUninitialized(NumVerts);
			DepthVerts.SetNumUninitialized(NumVerts);
			ValidVerts.SetNumZeroed(NumVerts);

			for (int32 i = 0; i < NumVerts; ++i)
			{
				const FVector W = CompToWorld.TransformPosition(FVector(Geom->UniqueVertices[i]));
				WorldVerts[i] = W;
				FVector2D L;
				double D = 0.0;
				if (ProjectLocal(W, L, D))
				{
					LocalVerts[i] = L;
					DepthVerts[i] = D;
					ValidVerts[i] = 1;

					if (bWantVertex)
					{
						const double Dist2D = FVector2D::Distance(CursorLocal, L);
						if (Dist2D < SnapRadiusLocal)
						{
							// Slightly favor front-facing vertices over backside corners occluded behind the hit surface
							const double OcclusionPenalty = (bHasSurfaceHit && D > SurfaceHitDepth + 15.0) ? 10.0 : 0.0;
							const double Score = Dist2D + OcclusionPenalty;
							if (Score < BestVertScore)
							{
								BestVertScore = Score;
								BestVertWorld = W;
								bFoundVert = true;
							}
						}
					}
				}
			}

			if (bWantEdgeCenter || bWantEdge)
			{
				for (const TPair<int32, int32>& Edge : Geom->SharpEdges)
				{
					const int32 A = Edge.Key;
					const int32 B = Edge.Value;
					if (!ValidVerts[A] || !ValidVerts[B])
					{
						continue;
					}

					const FVector& WA = WorldVerts[A];
					const FVector& WB = WorldVerts[B];
					const FVector2D& LA = LocalVerts[A];
					const FVector2D& LB = LocalVerts[B];

					if (bWantEdgeCenter)
					{
						const FVector WMid = (WA + WB) * 0.5;
						FVector2D LMid;
						double DMid = 0.0;
						if (ProjectLocal(WMid, LMid, DMid))
						{
							const double Dist2D = FVector2D::Distance(CursorLocal, LMid);
							if (Dist2D < SnapRadiusLocal * 0.90)
							{
								const double OcclusionPenalty = (bHasSurfaceHit && DMid > SurfaceHitDepth + 15.0) ? 10.0 : 0.0;
								const double Score = Dist2D + OcclusionPenalty;
								if (Score < BestMidScore)
								{
									BestMidScore = Score;
									BestMidWorld = WMid;
									bFoundMid = true;
								}
							}
						}
					}

					if (bWantEdge)
					{
						const FVector2D Seg = LB - LA;
						const double LenSq = Seg.SizeSquared();
						if (LenSq < 1.0)
						{
							continue;
						}
						const double T2D = FMath::Clamp(FVector2D::DotProduct(CursorLocal - LA, Seg) / LenSq, 0.0, 1.0);
						const FVector2D Closest2D = LA + Seg * T2D;
						const double Dist2D = FVector2D::Distance(CursorLocal, Closest2D);
						if (Dist2D < FMath::Min(15.0, SnapRadiusLocal * 0.65))
						{
							// Compute perspective-accurate 3D point along edge via ray-to-edge closest point
							FVector WEdge = FMath::Lerp(WA, WB, T2D);
							const FVector EdgeVec = WB - WA;
							const double EdgeLen = EdgeVec.Size();
							if (EdgeLen > KINDA_SMALL_NUMBER)
							{
								const FVector EdgeDir = EdgeVec / EdgeLen;
								double ParamS = 0.0;
								if (BlenderViewModeInternal::ClosestPointOnLineToRay(WA, EdgeDir, RayOrigin, RayDir, bPerspective, ParamS))
								{
									ParamS = FMath::Clamp(ParamS, 0.0, EdgeLen);
									WEdge = WA + EdgeDir * ParamS;
								}
							}
							const double DEdge = FVector::DotProduct(WEdge - ViewLoc, ViewForward);
							const double OcclusionPenalty = (bHasSurfaceHit && DEdge > SurfaceHitDepth + 15.0) ? 10.0 : 0.0;
							const double Score = Dist2D + OcclusionPenalty;
							if (Score < BestEdgeScore)
							{
								BestEdgeScore = Score;
								BestEdgeWorld = WEdge;
								bFoundEdge = true;
							}
						}
					}
				}
			}
		}
	}

	// 4. SkeletalMesh / BSP vertex fallback via UE 5.9 FSnappingUtils when StaticMesh vertex didn't hit
	if (bWantVertex && !bFoundVert)
	{
		const FVector VertexSeed = bHasSurfaceHit ? SurfaceHit.ImpactPoint : PivotWorld;
		FVector CandidateVertex = VertexSeed;
		FVector DummyNormal = FVector::UpVector;
		if (FSnappingUtils::SnapLocationToNearestVertex(
			CandidateVertex,
			PixelPos,
			VC,
			DummyNormal,
			/*bDrawVertHelpers=*/false,
			ActorsToIgnore))
		{
			FVector2D VertLocal;
			double VertDepth = 0.0;
			if (ProjectLocal(CandidateVertex, VertLocal, VertDepth))
			{
				const double Dist2D = FVector2D::Distance(CursorLocal, VertLocal);
				if (Dist2D < BestVertScore)
				{
					BestVertScore = Dist2D;
					BestVertWorld = CandidateVertex;
					bFoundVert = true;
				}
			}
		}
	}

	// 5. Control Rig control centers (in Animation Mode)
	bool bFoundCtrl = false;
	double BestCtrlDist = SnapRadiusLocal;
	FVector BestCtrlWorld = FVector::ZeroVector;
	if (bWantControl && TransformControlRigMode)
	{
		const TArray<UControlRig*> ActiveRigs = TransformControlRigMode->GetControlRigsArray(/*bIsVisible=*/true);
		for (UControlRig* Rig : ActiveRigs)
		{
			if (!Rig || !Rig->GetHierarchy())
			{
				continue;
			}
			const FTransform CompTransform = BlenderViewModeInternal::GetRigHostingWorldTransform(Rig);
			URigHierarchy* Hierarchy = Rig->GetHierarchy();
			TArray<FRigControlElement*> Controls;
			Rig->GetControlsInOrder(Controls);
			for (const FRigControlElement* Ctrl : Controls)
			{
				if (!Ctrl)
				{
					continue;
				}
				const ERigControlAnimationType AnimType = BlenderViewModeInternal::GetControlAnimationTypeCompat(Hierarchy, Ctrl);
				if (AnimType != ERigControlAnimationType::AnimationControl &&
					AnimType != ERigControlAnimationType::ProxyControl)
				{
					continue;
				}
				if (bIgnoreDraggedTargets && IgnoredControls.Contains(Ctrl->GetKey()))
				{
					continue;
				}

				const FVector CtrlWorld = (Rig->GetControlGlobalTransform(Ctrl->GetFName()) * CompTransform).GetLocation();
				FVector2D CtrlLocal;
				double CtrlDepth = 0.0;
				if (ProjectLocal(CtrlWorld, CtrlLocal, CtrlDepth))
				{
					const double Dist2D = FVector2D::Distance(CursorLocal, CtrlLocal);
					if (Dist2D < BestCtrlDist)
					{
						BestCtrlDist = Dist2D;
						BestCtrlWorld = CtrlWorld;
						bFoundCtrl = true;
					}
				}
			}
		}
	}

	// Priority resolution (matches Blender: Vertex > Edge Center > Control > Edge > Face)
	if (bFoundVert)
	{
		OutWorldPos = BestVertWorld;
		OutKind = EBlenderSnapKind::Vertex;
		return true;
	}
	if (bFoundMid)
	{
		OutWorldPos = BestMidWorld;
		OutKind = EBlenderSnapKind::EdgeCenter;
		return true;
	}
	if (bFoundCtrl)
	{
		OutWorldPos = BestCtrlWorld;
		OutKind = EBlenderSnapKind::Control;
		return true;
	}
	if (bFoundEdge)
	{
		OutWorldPos = BestEdgeWorld;
		OutKind = EBlenderSnapKind::Edge;
		return true;
	}
	if (bWantFace && bHasSurfaceHit)
	{
		OutWorldPos = SurfaceHit.ImpactPoint;
		OutKind = EBlenderSnapKind::Surface;
		return true;
	}

	// Empty-space plane fallback ONLY when picking Base so user can always confirm a pivot even in mid-air
	if (!bIgnoreDraggedTargets && !RayDir.IsNearlyZero())
	{
		FVector PlaneHit;
		if (BlenderViewModeInternal::IntersectRayWithPlane(
			RayOrigin,
			RayDir,
			PivotWorld,
			ViewForward,
			bPerspective,
			PlaneHit))
		{
			OutWorldPos = PlaneHit;
			OutKind = EBlenderSnapKind::Plane;
			return true;
		}
	}

	return false;
}

void FBlenderViewModeInputProcessor::BeginPickSnapBase(const FVector2D& CursorScreenPos)
{
	if (TransformMode == EBlenderTransformMode::None || !IsEditorViewportValid(TransformViewportClient))
	{
		return;
	}

	bPickingSnapBase = true;
	bHasActiveSnapTarget = false;
	ActiveSnapTargetKind = EBlenderSnapKind::None;

	// Restore selection to initial pose while picking the base point on the model (matching Blender B-key behavior)
	RestoreTargetsToInitialPoseForPreview();

	UpdatePickSnapBase(CursorScreenPos);
}

void FBlenderViewModeInputProcessor::UpdatePickSnapBase(const FVector2D& CursorScreenPos)
{
	if (!bPickingSnapBase || !IsEditorViewportValid(TransformViewportClient))
	{
		return;
	}

	TransformLastScreenPos = CursorScreenPos;
	if (!ProbeSnapPoint(TransformViewportClient, CursorScreenPos, /*bIgnoreDraggedTargets=*/false, HoverSnapBaseWorld, HoverSnapBaseKind))
	{
		HoverSnapBaseWorld = PivotWorld;
		HoverSnapBaseKind = EBlenderSnapKind::None;
	}
	RefreshOverlay();
}

void FBlenderViewModeInputProcessor::ConfirmPickSnapBase(const FVector2D& CursorScreenPos)
{
	if (!bPickingSnapBase || !IsEditorViewportValid(TransformViewportClient))
	{
		return;
	}

	TransformLastScreenPos = CursorScreenPos;
	ProbeSnapPoint(TransformViewportClient, CursorScreenPos, /*bIgnoreDraggedTargets=*/false, HoverSnapBaseWorld, HoverSnapBaseKind);

	bPickingSnapBase = false;
	bHasCustomSnapBase = true;
	SnapBaseWorld = HoverSnapBaseWorld;
	SnapBaseKind = HoverSnapBaseKind;

	// Use the picked Base point as both the Move snap anchor AND the temporary Rotate/Scale pivot
	PivotWorld = SnapBaseWorld;

	FVector2D CurPixel;
	if (ScreenToViewportPixel(TransformViewportClient, CursorScreenPos, CurPixel))
	{
		TransformStartPixel = CurPixel;
		TransformEffectivePixel = CurPixel;
		RefreshPivotPixelBaseline(TransformViewportClient, CurPixel);
	}

	bHasActiveSnapTarget = false;
	ActiveSnapTargetKind = EBlenderSnapKind::None;

	ApplyModalTransformFromState(/*bFinalCommit=*/false);
	RefreshOverlay();
}

void FBlenderViewModeInputProcessor::CancelPickSnapBase()
{
	if (!bPickingSnapBase)
	{
		return;
	}

	bPickingSnapBase = false;
	ApplyModalTransformFromState(/*bFinalCommit=*/false);
	RefreshOverlay();
}

void FBlenderViewModeInputProcessor::SwitchModalTransformMode(EBlenderTransformMode NewMode)
{
	if (TransformMode == NewMode || NewMode == EBlenderTransformMode::None)
	{
		return;
	}

	TransformMode = NewMode;
	NumericInput.Reset();
	BlenderViewModeInternal::GMouseDirState.Reset();
	BlenderViewModeInternal::GMmbAxisPickState.Reset();
	TransformStartPixel = TransformEffectivePixel;
	const FVector2D StartVec = TransformStartPixel - PivotPixel;
	LastCursorAngleRad = FMath::Atan2(StartVec.Y, StartVec.X);
	AccumulatedAngleRad = 0.0;
	StartScaleDist = FMath::Max(25.0, StartVec.Size());
	AccumulatedScaleDist = StartScaleDist;

	ApplyModalTransformFromState(/*bFinalCommit=*/false);
	RefreshOverlay();
}

void FBlenderViewModeInputProcessor::ToggleAxisConstraint(EBlenderAxisConstraint SingleAxis, bool bPlaneLock)
{
	EBlenderAxisConstraint TargetConstraint = SingleAxis;
	if (bPlaneLock)
	{
		switch (SingleAxis)
		{
		case EBlenderAxisConstraint::AxisX: TargetConstraint = EBlenderAxisConstraint::PlaneYZ; break;
		case EBlenderAxisConstraint::AxisY: TargetConstraint = EBlenderAxisConstraint::PlaneXZ; break;
		case EBlenderAxisConstraint::AxisZ: TargetConstraint = EBlenderAxisConstraint::PlaneXY; break;
		default: break;
		}
	}

	if (AxisConstraint != TargetConstraint)
	{
		AxisConstraint = TargetConstraint;
		ConstraintSpace = EBlenderConstraintSpace::Global;
	}
	else if (ConstraintSpace == EBlenderConstraintSpace::Global)
	{
		ConstraintSpace = EBlenderConstraintSpace::Local;
	}
	else
	{
		AxisConstraint = EBlenderAxisConstraint::None;
		ConstraintSpace = EBlenderConstraintSpace::Global;
	}

	ApplyModalTransformFromState(/*bFinalCommit=*/false);
	RefreshOverlay();
}

void FBlenderViewModeInputProcessor::ClearAxisConstraint()
{
	AxisConstraint = EBlenderAxisConstraint::None;
	ConstraintSpace = EBlenderConstraintSpace::Global;
	ApplyModalTransformFromState(/*bFinalCommit=*/false);
	RefreshOverlay();
}

bool FBlenderViewModeInputProcessor::TryHandleNumericKey(const FKey& Key)
{
	TCHAR DigitChar = 0;

	if (Key == EKeys::Zero || Key == EKeys::NumPadZero) DigitChar = TEXT('0');
	else if (Key == EKeys::One || Key == EKeys::NumPadOne) DigitChar = TEXT('1');
	else if (Key == EKeys::Two || Key == EKeys::NumPadTwo) DigitChar = TEXT('2');
	else if (Key == EKeys::Three || Key == EKeys::NumPadThree) DigitChar = TEXT('3');
	else if (Key == EKeys::Four || Key == EKeys::NumPadFour) DigitChar = TEXT('4');
	else if (Key == EKeys::Five || Key == EKeys::NumPadFive) DigitChar = TEXT('5');
	else if (Key == EKeys::Six || Key == EKeys::NumPadSix) DigitChar = TEXT('6');
	else if (Key == EKeys::Seven || Key == EKeys::NumPadSeven) DigitChar = TEXT('7');
	else if (Key == EKeys::Eight || Key == EKeys::NumPadEight) DigitChar = TEXT('8');
	else if (Key == EKeys::Nine || Key == EKeys::NumPadNine) DigitChar = TEXT('9');
	else if (Key == EKeys::Period || Key == EKeys::Decimal)
	{
		if (!NumericInput.Contains(TEXT(".")))
		{
			if (NumericInput.IsEmpty())
			{
				BlenderViewModeInternal::GMouseDirState.FreezeForNumeric();
			}
			if (NumericInput.IsEmpty() || NumericInput == TEXT("-"))
			{
				NumericInput += TEXT("0");
			}
			NumericInput += TEXT(".");
			ApplyModalTransformFromState(/*bFinalCommit=*/false);
			RefreshOverlay();
		}
		return true;
	}
	else if (Key == EKeys::Hyphen || Key == EKeys::Subtract)
	{
		if (NumericInput.IsEmpty())
		{
			BlenderViewModeInternal::GMouseDirState.FreezeForNumeric();
		}
		if (NumericInput.StartsWith(TEXT("-")))
		{
			NumericInput.RemoveAt(0);
		}
		else
		{
			NumericInput = TEXT("-") + NumericInput;
		}
		ApplyModalTransformFromState(/*bFinalCommit=*/false);
		RefreshOverlay();
		return true;
	}
	else if (Key == EKeys::BackSpace)
	{
		if (!NumericInput.IsEmpty())
		{
			NumericInput.RemoveAt(NumericInput.Len() - 1);
			if (NumericInput.IsEmpty())
			{
				BlenderViewModeInternal::GMouseDirState.bFrozenForNumeric = false;
			}
			ApplyModalTransformFromState(/*bFinalCommit=*/false);
			RefreshOverlay();
		}
		return true;
	}
	else
	{
		return false;
	}

	if (NumericInput.Len() < 16)
	{
		if (NumericInput.IsEmpty())
		{
			BlenderViewModeInternal::GMouseDirState.FreezeForNumeric();
		}
		NumericInput.AppendChar(DigitChar);
		ApplyModalTransformFromState(/*bFinalCommit=*/false);
		RefreshOverlay();
	}
	return true;
}

bool FBlenderViewModeInputProcessor::TryParseNumericValue(double& OutValue) const
{
	if (NumericInput.IsEmpty() || NumericInput == TEXT("-") || NumericInput == TEXT(".") || NumericInput == TEXT("-."))
	{
		return false;
	}
	OutValue = FCString::Atod(*NumericInput);
	return FMath::IsFinite(OutValue);
}

void FBlenderViewModeInputProcessor::UpdateModalTransform(const FVector2D& CursorScreenPos, bool bShiftHeld, bool bCtrlHeld)
{
	if (!IsEditorViewportValid(TransformViewportClient))
	{
		CancelModalTransform();
		return;
	}

	if (bPickingSnapBase)
	{
		UpdatePickSnapBase(CursorScreenPos);
		return;
	}

	FVector2D CurPixel, LastPixel;
	if (!ScreenToViewportPixel(TransformViewportClient, CursorScreenPos, CurPixel) ||
		!ScreenToViewportPixel(TransformViewportClient, TransformLastScreenPos, LastPixel))
	{
		TransformLastScreenPos = CursorScreenPos;
		return;
	}
	TransformLastScreenPos = CursorScreenPos;

	bCtrlHeldDuringTransform = bCtrlHeld;

	const UBlenderViewModeSettings* Settings = GetDefault<UBlenderViewModeSettings>();
	const double Precision = (bShiftHeld && Settings) ? static_cast<double>(Settings->PrecisionMultiplier) : 1.0;

	const FVector2D PixelDelta = (CurPixel - LastPixel) * Precision;
	TransformEffectivePixel += PixelDelta;

	// Incremental unwrapped angle for Rotate
	const FVector2D PrevFromPivot = LastPixel - PivotPixel;
	const FVector2D CurFromPivot = CurPixel - PivotPixel;
	if (PrevFromPivot.SizeSquared() > 4.0 && CurFromPivot.SizeSquared() > 4.0)
	{
		const double CurAngle = FMath::Atan2(CurFromPivot.Y, CurFromPivot.X);
		double DeltaAngle = CurAngle - LastCursorAngleRad;
		while (DeltaAngle > PI) DeltaAngle -= 2.0 * PI;
		while (DeltaAngle < -PI) DeltaAngle += 2.0 * PI;
		AccumulatedAngleRad += DeltaAngle * Precision;
		LastCursorAngleRad = CurAngle;
	}

	// Incremental distance delta for Scale
	const double PrevDist = PrevFromPivot.Size();
	const double CurDist = CurFromPivot.Size();
	AccumulatedScaleDist += (CurDist - PrevDist) * Precision;

	// Live Alt+LMB / MMB auto-constrain axis dragging (matches Blender & smart_transform v0.2.1)
	if (BlenderViewModeInternal::GMmbAxisPickState.bDragging)
	{
		const FVector2D MmbDelta = CurPixel - BlenderViewModeInternal::GMmbAxisPickState.StartPixel;
		if (MmbDelta.Size() >= 6.0)
		{
			BlenderViewModeInternal::GMmbAxisPickState.bDragged = true;
			const bool bUsePlane = (bShiftHeld || BlenderViewModeInternal::GMmbAxisPickState.bPlaneMode)
				&& (TransformMode != EBlenderTransformMode::Rotate);
			const EBlenderAxisConstraint BestSingle = BlenderViewModeInternal::PickBestGlobalAxisFromDelta2D(
				TransformViewportClient, PivotWorld, MmbDelta);
			const EBlenderAxisConstraint Desired = bUsePlane
				? BlenderViewModeInternal::ToPlaneConstraint(BestSingle)
				: BestSingle;
			ConstraintSpace = EBlenderConstraintSpace::Global;
			AxisConstraint = Desired;
		}
	}

	// Move target snapping:
	// - Normal G: active while holding Ctrl (snaps Pivot -> Target)
	// - After G->B: active automatically when NOT holding Ctrl (snaps SnapBase -> Target; Ctrl pauses)
	if (IsMoveTargetSnapActive())
	{
		bHasActiveSnapTarget = ProbeSnapPoint(
			TransformViewportClient,
			CursorScreenPos,
			/*bIgnoreDraggedTargets=*/true,
			ActiveSnapTargetWorld,
			ActiveSnapTargetKind);
	}
	else
	{
		bHasActiveSnapTarget = false;
		ActiveSnapTargetKind = EBlenderSnapKind::None;
	}

	if (NumericInput.IsEmpty())
	{
		ApplyModalTransformFromState(/*bFinalCommit=*/false);
	}
	RefreshOverlay();
}

bool FBlenderViewModeInputProcessor::IsMoveTargetSnapActive() const
{
	return TransformMode == EBlenderTransformMode::Translate
		&& !bPickingSnapBase
		&& NumericInput.IsEmpty()
		&& (bHasCustomSnapBase != bCtrlHeldDuringTransform);
}

bool FBlenderViewModeInputProcessor::IsRotateGridSnapActive() const
{
	return TransformMode == EBlenderTransformMode::Rotate
		&& !bPickingSnapBase
		&& NumericInput.IsEmpty()
		&& (FSnappingUtils::IsRotationSnapEnabled() != bCtrlHeldDuringTransform);
}

bool FBlenderViewModeInputProcessor::IsScaleGridSnapActive() const
{
	return TransformMode == EBlenderTransformMode::Scale
		&& !bPickingSnapBase
		&& NumericInput.IsEmpty()
		&& (FSnappingUtils::IsScaleSnapEnabled() != bCtrlHeldDuringTransform);
}

FVector FBlenderViewModeInputProcessor::ApplyMoveGridSnap(const FVector& DeltaWorld) const
{
	if (!GEditor || !FSnappingUtils::IsSnapToGridEnabled())
	{
		return DeltaWorld;
	}

	const double Grid = static_cast<double>(GEditor->GetGridSize());
	if (Grid <= KINDA_SMALL_NUMBER)
	{
		return DeltaWorld;
	}

	auto Quantize = [Grid](double Val) -> double
	{
		return FMath::RoundToDouble(Val / Grid) * Grid;
	};

	if (AxisConstraint == EBlenderAxisConstraint::AxisX ||
		AxisConstraint == EBlenderAxisConstraint::AxisY ||
		AxisConstraint == EBlenderAxisConstraint::AxisZ)
	{
		const FVector AxisDir = GetConstraintAxisWorld(AxisConstraint, ConstraintSpace);
		const double Proj = FVector::DotProduct(DeltaWorld, AxisDir);
		return AxisDir * Quantize(Proj);
	}

	if (AxisConstraint == EBlenderAxisConstraint::PlaneYZ ||
		AxisConstraint == EBlenderAxisConstraint::PlaneXZ ||
		AxisConstraint == EBlenderAxisConstraint::PlaneXY)
	{
		EBlenderAxisConstraint FirstAxis = EBlenderAxisConstraint::AxisX;
		EBlenderAxisConstraint SecondAxis = EBlenderAxisConstraint::AxisY;
		if (AxisConstraint == EBlenderAxisConstraint::PlaneYZ)
		{
			FirstAxis = EBlenderAxisConstraint::AxisY;
			SecondAxis = EBlenderAxisConstraint::AxisZ;
		}
		else if (AxisConstraint == EBlenderAxisConstraint::PlaneXZ)
		{
			FirstAxis = EBlenderAxisConstraint::AxisX;
			SecondAxis = EBlenderAxisConstraint::AxisZ;
		}
		const FVector DirA = GetConstraintAxisWorld(FirstAxis, ConstraintSpace);
		const FVector DirB = GetConstraintAxisWorld(SecondAxis, ConstraintSpace);
		return DirA * Quantize(FVector::DotProduct(DeltaWorld, DirA))
			+ DirB * Quantize(FVector::DotProduct(DeltaWorld, DirB));
	}

	return FVector(Quantize(DeltaWorld.X), Quantize(DeltaWorld.Y), Quantize(DeltaWorld.Z));
}

FVector FBlenderViewModeInputProcessor::GetConstraintAxisWorld(EBlenderAxisConstraint Axis, EBlenderConstraintSpace Space) const
{
	FVector LocalAxis = FVector::XAxisVector;
	switch (Axis)
	{
	case EBlenderAxisConstraint::AxisX:
	case EBlenderAxisConstraint::PlaneYZ:
		LocalAxis = FVector::XAxisVector;
		break;
	case EBlenderAxisConstraint::AxisY:
	case EBlenderAxisConstraint::PlaneXZ:
		LocalAxis = FVector::YAxisVector;
		break;
	case EBlenderAxisConstraint::AxisZ:
	case EBlenderAxisConstraint::PlaneXY:
		LocalAxis = FVector::ZAxisVector;
		break;
	default:
		return FVector::XAxisVector;
	}

	return (Space == EBlenderConstraintSpace::Local)
		? LocalBasisWorld.RotateVector(LocalAxis).GetSafeNormal()
		: LocalAxis;
}

FVector FBlenderViewModeInputProcessor::ComputeMoveDeltaWorld(FEditorViewportClient* VC) const
{
	const FVector ViewForward = VC->GetViewRotation().Vector();
	const FVector ViewRight = FRotationMatrix(VC->GetViewRotation()).GetScaledAxis(EAxis::Y);

	double NumericVal = 0.0;
	if (TryParseNumericValue(NumericVal))
	{
		const double AxisDirSign = BlenderViewModeInternal::GMouseDirState.bFrozenForNumeric
			? BlenderViewModeInternal::GMouseDirState.FrozenMoveAxisSign
			: 1.0;

		if (AxisConstraint == EBlenderAxisConstraint::AxisX ||
			AxisConstraint == EBlenderAxisConstraint::AxisY ||
			AxisConstraint == EBlenderAxisConstraint::AxisZ)
		{
			return GetConstraintAxisWorld(AxisConstraint, ConstraintSpace) * (NumericVal * AxisDirSign);
		}
		if (AxisConstraint == EBlenderAxisConstraint::PlaneYZ ||
			AxisConstraint == EBlenderAxisConstraint::PlaneXZ ||
			AxisConstraint == EBlenderAxisConstraint::PlaneXY)
		{
			if (BlenderViewModeInternal::GMouseDirState.bFrozenForNumeric &&
				BlenderViewModeInternal::GMouseDirState.bFrozenHasMoveFreeDir)
			{
				const FVector ExcludedNormal = GetConstraintAxisWorld(AxisConstraint, ConstraintSpace);
				FVector PlaneDir = BlenderViewModeInternal::GMouseDirState.FrozenMoveFreeDirWorld;
				PlaneDir -= ExcludedNormal * FVector::DotProduct(PlaneDir, ExcludedNormal);
				if (PlaneDir.Normalize())
				{
					return PlaneDir * NumericVal;
				}
			}
			const EBlenderAxisConstraint FallbackAxis = (AxisConstraint == EBlenderAxisConstraint::PlaneYZ)
				? EBlenderAxisConstraint::AxisY
				: EBlenderAxisConstraint::AxisX;
			return GetConstraintAxisWorld(FallbackAxis, ConstraintSpace) * NumericVal;
		}
		if (BlenderViewModeInternal::GMouseDirState.bFrozenForNumeric &&
			BlenderViewModeInternal::GMouseDirState.bFrozenHasMoveFreeDir)
		{
			return BlenderViewModeInternal::GMouseDirState.FrozenMoveFreeDirWorld * NumericVal;
		}
		return ViewRight * NumericVal;
	}

	auto RecordMouseMoveDirection = [&](const FVector& DeltaWorld) -> FVector
	{
		if (AxisConstraint == EBlenderAxisConstraint::AxisX ||
			AxisConstraint == EBlenderAxisConstraint::AxisY ||
			AxisConstraint == EBlenderAxisConstraint::AxisZ)
		{
			const FVector AxisDir = GetConstraintAxisWorld(AxisConstraint, ConstraintSpace);
			const double SignedProj = FVector::DotProduct(DeltaWorld, AxisDir);
			if (FMath::Abs(SignedProj) > 0.25)
			{
				BlenderViewModeInternal::GMouseDirState.MoveAxisSign = (SignedProj >= 0.0) ? 1.0 : -1.0;
				BlenderViewModeInternal::GMouseDirState.MoveFreeDirWorld = AxisDir * BlenderViewModeInternal::GMouseDirState.MoveAxisSign;
				BlenderViewModeInternal::GMouseDirState.bHasMoveDir = true;
			}
		}
		else if (DeltaWorld.SizeSquared() > 0.0625)
		{
			BlenderViewModeInternal::GMouseDirState.MoveFreeDirWorld = DeltaWorld.GetSafeNormal();
			BlenderViewModeInternal::GMouseDirState.bHasMoveDir = true;
		}
		return DeltaWorld;
	};

	// Target snap delta:
	// - Normal G + Ctrl: snaps PivotWorld -> ActiveSnapTargetWorld
	// - G -> B (without Ctrl): snaps SnapBaseWorld -> ActiveSnapTargetWorld
	if (IsMoveTargetSnapActive() && bHasActiveSnapTarget)
	{
		const FVector AnchorWorld = bHasCustomSnapBase ? SnapBaseWorld : PivotWorld;
		const FVector RawDelta = ActiveSnapTargetWorld - AnchorWorld;
		if (AxisConstraint == EBlenderAxisConstraint::AxisX ||
			AxisConstraint == EBlenderAxisConstraint::AxisY ||
			AxisConstraint == EBlenderAxisConstraint::AxisZ)
		{
			const FVector AxisDir = GetConstraintAxisWorld(AxisConstraint, ConstraintSpace);
			return RecordMouseMoveDirection(AxisDir * FVector::DotProduct(RawDelta, AxisDir));
		}
		if (AxisConstraint == EBlenderAxisConstraint::PlaneYZ ||
			AxisConstraint == EBlenderAxisConstraint::PlaneXZ ||
			AxisConstraint == EBlenderAxisConstraint::PlaneXY)
		{
			const FVector ExcludedNormal = GetConstraintAxisWorld(AxisConstraint, ConstraintSpace);
			return RecordMouseMoveDirection(RawDelta - ExcludedNormal * FVector::DotProduct(RawDelta, ExcludedNormal));
		}
		return RecordMouseMoveDirection(RawDelta);
	}

	FVector StartOrigin, StartDir, CurOrigin, CurDir;
	if (!DeprojectViewportPixel(VC, TransformStartPixel, StartOrigin, StartDir) ||
		!DeprojectViewportPixel(VC, TransformEffectivePixel, CurOrigin, CurDir))
	{
		return FVector::ZeroVector;
	}

	const bool bPerspective = VC->IsPerspective();

	// Compute baseline camera-plane delta (always well-conditioned)
	FVector StartCamHit = PivotWorld, CurCamHit = PivotWorld;
	const bool bHasCamPlane =
		BlenderViewModeInternal::IntersectRayWithPlane(StartOrigin, StartDir, PivotWorld, ViewForward, bPerspective, StartCamHit) &&
		BlenderViewModeInternal::IntersectRayWithPlane(CurOrigin, CurDir, PivotWorld, ViewForward, bPerspective, CurCamHit);
	const FVector CamPlaneDelta = bHasCamPlane ? (CurCamHit - StartCamHit) : FVector::ZeroVector;

	if (AxisConstraint == EBlenderAxisConstraint::None)
	{
		return ApplyMoveGridSnap(RecordMouseMoveDirection(CamPlaneDelta));
	}

	if (AxisConstraint == EBlenderAxisConstraint::AxisX ||
		AxisConstraint == EBlenderAxisConstraint::AxisY ||
		AxisConstraint == EBlenderAxisConstraint::AxisZ)
	{
		const FVector AxisDir = GetConstraintAxisWorld(AxisConstraint, ConstraintSpace);
		double S0 = 0.0, S1 = 0.0;
		// Use exact ray-line closest point when angle isn't grazing
		if (FMath::Abs(FVector::DotProduct(ViewForward, AxisDir)) < 0.92 &&
			BlenderViewModeInternal::ClosestPointOnLineToRay(PivotWorld, AxisDir, StartOrigin, StartDir, bPerspective, S0) &&
			BlenderViewModeInternal::ClosestPointOnLineToRay(PivotWorld, AxisDir, CurOrigin, CurDir, bPerspective, S1))
		{
			return ApplyMoveGridSnap(RecordMouseMoveDirection(AxisDir * (S1 - S0)));
		}
		// Grazing-angle fallback: project screen-plane delta onto axis
		return ApplyMoveGridSnap(RecordMouseMoveDirection(AxisDir * FVector::DotProduct(CamPlaneDelta, AxisDir)));
	}

	// Plane constraint (PlaneYZ / PlaneXZ / PlaneXY)
	const FVector ExcludedNormal = GetConstraintAxisWorld(AxisConstraint, ConstraintSpace);
	FVector StartPlaneHit = PivotWorld, CurPlaneHit = PivotWorld;
	if (FMath::Abs(FVector::DotProduct(ViewForward, ExcludedNormal)) > 0.12 &&
		BlenderViewModeInternal::IntersectRayWithPlane(StartOrigin, StartDir, PivotWorld, ExcludedNormal, bPerspective, StartPlaneHit) &&
		BlenderViewModeInternal::IntersectRayWithPlane(CurOrigin, CurDir, PivotWorld, ExcludedNormal, bPerspective, CurPlaneHit))
	{
		return ApplyMoveGridSnap(RecordMouseMoveDirection(CurPlaneHit - StartPlaneHit));
	}

	// Edge-on fallback: project screen-plane delta onto the constraint plane
	return ApplyMoveGridSnap(RecordMouseMoveDirection(CamPlaneDelta - ExcludedNormal * FVector::DotProduct(CamPlaneDelta, ExcludedNormal)));
}

void FBlenderViewModeInputProcessor::ComputeRotateAxisAndAngleDeg(
	FEditorViewportClient* VC,
	FVector& OutAxisWorld,
	double& OutAngleDeg) const
{
	const FVector ViewForward = VC->GetViewRotation().Vector();

	if (AxisConstraint == EBlenderAxisConstraint::AxisX ||
		AxisConstraint == EBlenderAxisConstraint::AxisY ||
		AxisConstraint == EBlenderAxisConstraint::AxisZ)
	{
		OutAxisWorld = GetConstraintAxisWorld(AxisConstraint, ConstraintSpace);
	}
	else if (AxisConstraint == EBlenderAxisConstraint::PlaneYZ ||
		AxisConstraint == EBlenderAxisConstraint::PlaneXZ ||
		AxisConstraint == EBlenderAxisConstraint::PlaneXY)
	{
		// Locking a plane in rotate mode rotates around its normal axis
		OutAxisWorld = GetConstraintAxisWorld(AxisConstraint, ConstraintSpace);
	}
	else
	{
		OutAxisWorld = ViewForward;
	}

	double NumericVal = 0.0;
	if (TryParseNumericValue(NumericVal))
	{
		const double RotDirSign = BlenderViewModeInternal::GMouseDirState.bFrozenForNumeric
			? BlenderViewModeInternal::GMouseDirState.FrozenRotateSign
			: 1.0;
		OutAngleDeg = NumericVal * RotDirSign;
		return;
	}

	// Match screen clockwise drag with visual rotation around the chosen axis
	const double FacingSign = (FVector::DotProduct(OutAxisWorld, ViewForward) >= 0.0) ? 1.0 : -1.0;
	OutAngleDeg = FMath::RadiansToDegrees(AccumulatedAngleRad) * FacingSign;
	if (FMath::Abs(OutAngleDeg) > 0.25)
	{
		BlenderViewModeInternal::GMouseDirState.RotateSign = (OutAngleDeg >= 0.0) ? 1.0 : -1.0;
		BlenderViewModeInternal::GMouseDirState.bHasRotateDir = true;
	}

	// UE native rotation grid snap (Ctrl acts as Blender-style invert toggle)
	if (IsRotateGridSnapActive() && GEditor)
	{
		const FRotator RotGrid = GEditor->GetRotGridSize();
		const double StepDeg = (RotGrid.Yaw > KINDA_SMALL_NUMBER) ? static_cast<double>(RotGrid.Yaw) :
			((RotGrid.Pitch > KINDA_SMALL_NUMBER) ? static_cast<double>(RotGrid.Pitch) : 10.0);
		OutAngleDeg = FMath::RoundToDouble(OutAngleDeg / StepDeg) * StepDeg;
	}
}

FVector FBlenderViewModeInputProcessor::ComputeScaleFactors() const
{
	double Scalar = 1.0;
	double NumericVal = 0.0;
	if (TryParseNumericValue(NumericVal))
	{
		Scalar = NumericVal;
	}
	else
	{
		Scalar = FMath::Clamp(AccumulatedScaleDist / FMath::Max(25.0, StartScaleDist), 0.01, 100.0);

		// UE native scale grid snap (Ctrl acts as Blender-style invert toggle)
		if (IsScaleGridSnapActive() && GEditor)
		{
			const double StepScale = static_cast<double>(GEditor->GetScaleGridSize());
			if (StepScale > KINDA_SMALL_NUMBER)
			{
				Scalar = FMath::Max(StepScale, FMath::RoundToDouble(Scalar / StepScale) * StepScale);
			}
		}
	}

	switch (AxisConstraint)
	{
	case EBlenderAxisConstraint::AxisX:   return FVector(Scalar, 1.0, 1.0);
	case EBlenderAxisConstraint::AxisY:   return FVector(1.0, Scalar, 1.0);
	case EBlenderAxisConstraint::AxisZ:   return FVector(1.0, 1.0, Scalar);
	case EBlenderAxisConstraint::PlaneYZ: return FVector(1.0, Scalar, Scalar);
	case EBlenderAxisConstraint::PlaneXZ: return FVector(Scalar, 1.0, Scalar);
	case EBlenderAxisConstraint::PlaneXY: return FVector(Scalar, Scalar, 1.0);
	default:                              return FVector(Scalar, Scalar, Scalar);
	}
}

void FBlenderViewModeInputProcessor::ApplyModalTransformFromState(bool bFinalCommit)
{
	if (!IsEditorViewportValid(TransformViewportClient))
	{
		return;
	}

	FVector MoveDeltaWorld = FVector::ZeroVector;
	FVector RotAxisWorld = FVector::ZAxisVector;
	double RotAngleDeg = 0.0;
	FQuat DeltaRotQuat = FQuat::Identity;
	FVector ScaleFactors = FVector::OneVector;

	if (TransformMode == EBlenderTransformMode::Translate)
	{
		MoveDeltaWorld = ComputeMoveDeltaWorld(TransformViewportClient);
		LastDisplayedVector = MoveDeltaWorld;
		if (AxisConstraint == EBlenderAxisConstraint::AxisX ||
			AxisConstraint == EBlenderAxisConstraint::AxisY ||
			AxisConstraint == EBlenderAxisConstraint::AxisZ)
		{
			LastDisplayedScalar = FVector::DotProduct(MoveDeltaWorld, GetConstraintAxisWorld(AxisConstraint, ConstraintSpace));
		}
		else
		{
			LastDisplayedScalar = MoveDeltaWorld.Size();
		}
	}
	else if (TransformMode == EBlenderTransformMode::Rotate)
	{
		ComputeRotateAxisAndAngleDeg(TransformViewportClient, RotAxisWorld, RotAngleDeg);
		DeltaRotQuat = FQuat(RotAxisWorld.GetSafeNormal(), FMath::DegreesToRadians(RotAngleDeg));
		LastDisplayedScalar = RotAngleDeg;
	}
	else if (TransformMode == EBlenderTransformMode::Scale)
	{
		ScaleFactors = ComputeScaleFactors();
		LastDisplayedVector = ScaleFactors;
		LastDisplayedScalar = (AxisConstraint == EBlenderAxisConstraint::AxisY) ? ScaleFactors.Y :
			((AxisConstraint == EBlenderAxisConstraint::AxisZ) ? ScaleFactors.Z : ScaleFactors.X);
	}

	auto ComputeNewWorldTransform = [&](const FTransform& InitialWorld) -> FTransform
	{
		FTransform Result = InitialWorld;
		if (TransformMode == EBlenderTransformMode::Translate)
		{
			Result.SetLocation(InitialWorld.GetLocation() + MoveDeltaWorld);
		}
		else if (TransformMode == EBlenderTransformMode::Rotate)
		{
			const FVector RelPos = InitialWorld.GetLocation() - PivotWorld;
			Result.SetLocation(PivotWorld + DeltaRotQuat.RotateVector(RelPos));
			Result.SetRotation((DeltaRotQuat * InitialWorld.GetRotation()).GetNormalized());
		}
		else if (TransformMode == EBlenderTransformMode::Scale)
		{
			const FQuat Basis = (ConstraintSpace == EBlenderConstraintSpace::Local) ? LocalBasisWorld : FQuat::Identity;
			const FVector RelInBasis = Basis.UnrotateVector(InitialWorld.GetLocation() - PivotWorld);
			const FVector ScaledRelWorld = Basis.RotateVector(RelInBasis * ScaleFactors);
			Result.SetLocation(PivotWorld + ScaledRelWorld);
			Result.SetScale3D(InitialWorld.GetScale3D() * ScaleFactors);
		}
		return Result;
	};

	// 1. Apply to Control Rig controls
	if (!ControlSnapshots.IsEmpty())
	{
		TSet<UControlRig*> DirtyRigs;

		// Only trigger Sequencer auto-key on final commit; keep drag preview key-free so canceling never leaves stray keys.
		// IMPORTANT: pass bFixEulerFlips = true so ControlElement->PreferredEulerAngles updates in sync;
		// Sequencer reads GetControlSpecifiedEulerAngle() when writing Rotation keyframes!
		FRigControlModifiedContext Context(bFinalCommit ? EControlRigSetKey::DoNotCare : EControlRigSetKey::Never);
		Context.EventName = FRigUnit_BeginExecution::EventName;
		Context.bConstraintUpdate = true;
		if (TransformMode == EBlenderTransformMode::Translate)
		{
			Context.KeyMask = static_cast<uint32>(EControlRigContextChannelToKey::Translation);
		}
		else if (TransformMode == EBlenderTransformMode::Rotate)
		{
			Context.KeyMask = static_cast<uint32>(EControlRigContextChannelToKey::Rotation);
		}
		else if (TransformMode == EBlenderTransformMode::Scale)
		{
			Context.KeyMask = static_cast<uint32>(EControlRigContextChannelToKey::Scale);
		}

		for (const FControlSnapshot& Snap : ControlSnapshots)
		{
			UControlRig* Rig = Snap.Rig.Get();
			if (!Rig)
			{
				continue;
			}

			const FTransform NewWorld = ComputeNewWorldTransform(Snap.InitialWorldTransform);
			const FTransform NewRigGlobal = NewWorld.GetRelativeTransform(Snap.ComponentTransform);

			Rig->SetControlGlobalTransform(
				Snap.Key.Name,
				NewRigGlobal,
				/*bNotify=*/true,
				Context,
				/*bSetupUndo=*/bFinalCommit,
				/*bPrintPythonCommands=*/false,
				/*bFixEulerFlips=*/true);

			DirtyRigs.Add(Rig);
		}

		for (UControlRig* Rig : DirtyRigs)
		{
			Rig->Evaluate_AnyThread();
		}
	}

	// 2. Apply to Selected Components
	for (const FComponentSnapshot& Snap : ComponentSnapshots)
	{
		if (USceneComponent* Comp = Snap.Component.Get())
		{
			Comp->SetWorldTransform(ComputeNewWorldTransform(Snap.InitialWorldTransform));
			if (AActor* Owner = Comp->GetOwner())
			{
				Owner->PostEditMove(bFinalCommit);
			}
		}
	}

	// 3. Apply to Selected Actors
	for (const FActorSnapshot& Snap : ActorSnapshots)
	{
		if (AActor* Actor = Snap.Actor.Get())
		{
			Actor->SetActorTransform(ComputeNewWorldTransform(Snap.InitialWorldTransform), /*bSweep=*/false, nullptr, ETeleportType::TeleportPhysics);
			Actor->PostEditMove(bFinalCommit);
		}
	}

	TransformViewportClient->Invalidate(false, false);
}

void FBlenderViewModeInputProcessor::ConfirmModalTransform()
{
	if (TransformMode == EBlenderTransformMode::None)
	{
		return;
	}

	ApplyModalTransformFromState(/*bFinalCommit=*/true);

	ControlRigScopes.Reset();

	if (ActiveTransactionIndex != INDEX_NONE && GEditor)
	{
		GEditor->EndTransaction();
		ActiveTransactionIndex = INDEX_NONE;
	}

	if (GEditor)
	{
		GEditor->NoteSelectionChange();
	}

	TransformMode = EBlenderTransformMode::None;
	AxisConstraint = EBlenderAxisConstraint::None;
	ConstraintSpace = EBlenderConstraintSpace::Global;
	NumericInput.Reset();
	BlenderViewModeInternal::GMouseDirState.Reset();
	BlenderViewModeInternal::GMmbAxisPickState.Reset();
	bPickingSnapBase = false;
	bHasCustomSnapBase = false;
	bHasActiveSnapTarget = false;
	bCtrlHeldDuringTransform = false;
	ControlSnapshots.Reset();
	ActorSnapshots.Reset();
	ComponentSnapshots.Reset();
	TransformViewportClient = nullptr;
	TransformControlRigMode = nullptr;
	DetachOverlay();
}

void FBlenderViewModeInputProcessor::CancelModalTransform()
{
	if (TransformMode == EBlenderTransformMode::None)
	{
		return;
	}

	// Restore exact initial transforms before canceling transaction
	if (!ControlSnapshots.IsEmpty())
	{
		TSet<UControlRig*> DirtyRigs;
		const FRigControlModifiedContext CancelContext(EControlRigSetKey::Never);

		for (const FControlSnapshot& Snap : ControlSnapshots)
		{
			if (UControlRig* Rig = Snap.Rig.Get())
			{
				Rig->SetControlLocalTransform(
					Snap.Key.Name,
					Snap.InitialLocalTransform,
					/*bNotify=*/true,
					CancelContext,
					/*bSetupUndo=*/false,
					/*bFixEulerFlips=*/true);
				if (URigHierarchy* Hierarchy = Rig->GetHierarchy())
				{
					if (FRigControlElement* ControlElem = Rig->FindControl(Snap.Key.Name))
					{
						Hierarchy->SetControlSpecifiedEulerAngle(ControlElem, Snap.InitialEulerAngles);
					}
				}
				DirtyRigs.Add(Rig);
			}
		}

		for (UControlRig* Rig : DirtyRigs)
		{
			Rig->Evaluate_AnyThread();
		}
	}

	for (const FComponentSnapshot& Snap : ComponentSnapshots)
	{
		if (USceneComponent* Comp = Snap.Component.Get())
		{
			Comp->SetWorldTransform(Snap.InitialWorldTransform);
			if (AActor* Owner = Comp->GetOwner())
			{
				Owner->PostEditMove(true);
			}
		}
	}

	for (const FActorSnapshot& Snap : ActorSnapshots)
	{
		if (AActor* Actor = Snap.Actor.Get())
		{
			Actor->SetActorTransform(Snap.InitialWorldTransform, /*bSweep=*/false, nullptr, ETeleportType::TeleportPhysics);
			Actor->PostEditMove(true);
		}
	}

	ControlRigScopes.Reset();

	if (ActiveTransactionIndex != INDEX_NONE && GEditor)
	{
		GEditor->CancelTransaction(ActiveTransactionIndex);
		ActiveTransactionIndex = INDEX_NONE;
	}

	if (IsEditorViewportValid(TransformViewportClient))
	{
		TransformViewportClient->Invalidate(false, false);
	}

	TransformMode = EBlenderTransformMode::None;
	AxisConstraint = EBlenderAxisConstraint::None;
	ConstraintSpace = EBlenderConstraintSpace::Global;
	NumericInput.Reset();
	BlenderViewModeInternal::GMouseDirState.Reset();
	BlenderViewModeInternal::GMmbAxisPickState.Reset();
	bPickingSnapBase = false;
	bHasCustomSnapBase = false;
	bHasActiveSnapTarget = false;
	bCtrlHeldDuringTransform = false;
	ControlSnapshots.Reset();
	ActorSnapshots.Reset();
	ComponentSnapshots.Reset();
	TransformViewportClient = nullptr;
	TransformControlRigMode = nullptr;
	DetachOverlay();
}

// ============================================================================
// Clear Transform (Alt+G / Alt+R / Alt+S)
// ============================================================================

bool FBlenderViewModeInputProcessor::ExecuteClearTransform(FEditorViewportClient* VC, EBlenderTransformMode ClearMode)
{
	if (!IsEditorViewportValid(VC) || !GEditor)
	{
		return false;
	}

	FText TxText = LOCTEXT("BlenderClearLocation", "Blender Clear Location");
	if (ClearMode == EBlenderTransformMode::Rotate)
	{
		TxText = LOCTEXT("BlenderClearRotation", "Blender Clear Rotation");
	}
	else if (ClearMode == EBlenderTransformMode::Scale)
	{
		TxText = LOCTEXT("BlenderClearScale", "Blender Clear Scale");
	}

	// 1. Control Rig controls
	FControlRigEditMode* ControlRigEditMode = nullptr;
	if (IsControlRigModeActive(VC, &ControlRigEditMode) && ControlRigEditMode)
	{
		const TArray<UControlRig*> ActiveRigs = ControlRigEditMode->GetControlRigsArray(/*bIsVisible=*/true);
		bool bAnyCleared = false;
		FScopedTransaction Transaction(TxText);
		FRigControlModifiedContext Context(EControlRigSetKey::DoNotCare);
		Context.EventName = FRigUnit_BeginExecution::EventName;
		if (ClearMode == EBlenderTransformMode::Translate)
		{
			Context.KeyMask = static_cast<uint32>(EControlRigContextChannelToKey::Translation);
		}
		else if (ClearMode == EBlenderTransformMode::Rotate)
		{
			Context.KeyMask = static_cast<uint32>(EControlRigContextChannelToKey::Rotation);
		}
		else if (ClearMode == EBlenderTransformMode::Scale)
		{
			Context.KeyMask = static_cast<uint32>(EControlRigContextChannelToKey::Scale);
		}

		for (UControlRig* Rig : ActiveRigs)
		{
			if (!Rig || !Rig->GetHierarchy())
			{
				continue;
			}
			const TArray<FRigElementKey> SelectedKeys = Rig->GetHierarchy()->GetSelectedKeys(ERigElementType::Control);
			TArray<FRigElementKey> ControlKeys;
			for (const FRigElementKey& Key : SelectedKeys)
			{
				if (Rig->FindControl(Key.Name))
				{
					ControlKeys.Add(Key);
				}
			}
			if (ControlKeys.IsEmpty())
			{
				continue;
			}

			Rig->Modify();
			Rig->GetHierarchy()->Modify();
			FControlRigInteractionScope Scope(Rig, ControlKeys);

			for (const FRigElementKey& Key : ControlKeys)
			{
				const FTransform InitialLocal = Rig->GetInitialLocalTransform(Key);
				FTransform NewLocal = Rig->GetControlLocalTransform(Key.Name);

				if (ClearMode == EBlenderTransformMode::Translate)
				{
					NewLocal.SetLocation(InitialLocal.GetLocation());
				}
				else if (ClearMode == EBlenderTransformMode::Rotate)
				{
					NewLocal.SetRotation(InitialLocal.GetRotation());
				}
				else if (ClearMode == EBlenderTransformMode::Scale)
				{
					NewLocal.SetScale3D(InitialLocal.GetScale3D());
				}

				Rig->SetControlLocalTransform(Key.Name, NewLocal, /*bNotify=*/true, Context, /*bSetupUndo=*/true, /*bFixEulerFlips=*/true);
				bAnyCleared = true;
			}

			Rig->Evaluate_AnyThread();
		}

		if (bAnyCleared)
		{
			VC->Invalidate(false, false);
			return true;
		}
		Transaction.Cancel();
	}

	// 2. Selected Actors
	if (USelection* ActorSelection = GEditor->GetSelectedActors())
	{
		TArray<AActor*> Actors;
		for (FSelectionIterator It(*ActorSelection); It; ++It)
		{
			if (AActor* Actor = Cast<AActor>(*It))
			{
				if (Actor->GetRootComponent())
				{
					Actors.Add(Actor);
				}
			}
		}

		if (!Actors.IsEmpty())
		{
			FScopedTransaction Transaction(TxText);
			for (AActor* Actor : Actors)
			{
				USceneComponent* Root = Actor->GetRootComponent();
				Actor->Modify();
				Root->Modify();

				if (ClearMode == EBlenderTransformMode::Translate)
				{
					Root->SetRelativeLocation(FVector::ZeroVector);
				}
				else if (ClearMode == EBlenderTransformMode::Rotate)
				{
					Root->SetRelativeRotation(FRotator::ZeroRotator);
				}
				else if (ClearMode == EBlenderTransformMode::Scale)
				{
					Root->SetRelativeScale3D(FVector::OneVector);
				}
				Actor->PostEditMove(true);
			}
			VC->Invalidate(false, false);
			return true;
		}
	}

	return false;
}

// ============================================================================
// Viewport Overlay HUD
// ============================================================================

void FBlenderViewModeInputProcessor::AttachOverlay(FEditorViewportClient* VC)
{
	DetachOverlay();

	const UBlenderViewModeSettings* Settings = GetDefault<UBlenderViewModeSettings>();
	if (!Settings || !Settings->bShowTransformHUD || !VC)
	{
		return;
	}

	TSharedPtr<SEditorViewport> Host = VC->GetEditorViewportWidget();
	if (!Host.IsValid())
	{
		return;
	}

	OverlayHostViewport = Host;
	OverlayWidget = SNew(SBlenderViewportOverlay);
	Host->AddOverlayWidget(OverlayWidget.ToSharedRef(), 100);
}

void FBlenderViewModeInputProcessor::DetachOverlay()
{
	if (OverlayWidget.IsValid())
	{
		if (TSharedPtr<SEditorViewport> Host = OverlayHostViewport.Pin())
		{
			Host->RemoveOverlayWidget(OverlayWidget.ToSharedRef());
		}
		OverlayWidget.Reset();
	}
	OverlayHostViewport.Reset();
}

void FBlenderViewModeInputProcessor::RefreshOverlay()
{
	if (!OverlayWidget.IsValid() || !IsEditorViewportValid(TransformViewportClient))
	{
		return;
	}

	FBlenderOverlayState State;
	State.bVisible = (TransformMode != EBlenderTransformMode::None);
	if (!State.bVisible)
	{
		OverlayWidget->UpdateState(State);
		return;
	}

	const UBlenderViewModeSettings* Settings = GetDefault<UBlenderViewModeSettings>();
	const FString XKeyName = (Settings && Settings->AxisXKey.IsValid()) ? Settings->AxisXKey.GetFName().ToString() : TEXT("X");
	const FString YKeyName = (Settings && Settings->AxisYKey.IsValid()) ? Settings->AxisYKey.GetFName().ToString() : TEXT("V");
	const FString ZKeyName = (Settings && Settings->AxisZKey.IsValid()) ? Settings->AxisZKey.GetFName().ToString() : TEXT("Z");
	const FString SnapBaseKeyName = (Settings && Settings->SnapBaseKey.IsValid()) ? Settings->SnapBaseKey.GetFName().ToString() : TEXT("B");
	TSharedPtr<SEditorViewport> Host = TransformViewportClient->GetEditorViewportWidget();

	// Special overlay layout while picking the Snap Base / Temporary Pivot (B key)
	if (bPickingSnapBase)
	{
		const bool bIsMove = (TransformMode == EBlenderTransformMode::Translate);
		const TCHAR* KindLabel = BlenderViewModeInternal::GetSnapKindLabel(HoverSnapBaseKind);
		State.AccentColor = BlenderViewModeInternal::ColorSnapBase;
		State.HeaderText = FString::Printf(
			TEXT("%s  [%s]"),
			bIsMove ? TEXT("PICK SNAP BASE") : TEXT("PICK TEMP PIVOT"),
			(KindLabel && *KindLabel) ? KindLabel : TEXT("Point"));
		State.SubText = FString::Printf(
			TEXT("Hover Vertex / Control / Surface · LMB Confirm · %s / RMB / Esc Back"),
			*SnapBaseKeyName);

		FVector2D BaseLocal;
		if (ProjectWorldToOverlayLocal(TransformViewportClient, HoverSnapBaseWorld, BaseLocal))
		{
			FBlenderOverlayMarker Marker;
			Marker.LocalPos = BaseLocal;
			Marker.Color = BlenderViewModeInternal::ColorSnapBase;
			Marker.Radius = 8.0f;
			Marker.Shape = BlenderViewModeInternal::GetSnapMarkerShape(HoverSnapBaseKind);
			Marker.Tag = BlenderViewModeInternal::GetSnapKindShortTag(HoverSnapBaseKind);
			State.Markers.Add(Marker);
		}

		OverlayWidget->UpdateState(State);
		return;
	}

	// Mode label & value string
	FString ModeStr;
	FString ValueStr;
	if (TransformMode == EBlenderTransformMode::Translate)
	{
		ModeStr = TEXT("MOVE");
		if (AxisConstraint == EBlenderAxisConstraint::AxisX ||
			AxisConstraint == EBlenderAxisConstraint::AxisY ||
			AxisConstraint == EBlenderAxisConstraint::AxisZ)
		{
			ValueStr = FString::Printf(TEXT("%+.1f cm"), LastDisplayedScalar);
		}
		else
		{
			ValueStr = FString::Printf(TEXT("Δ(%.1f, %.1f, %.1f) cm"),
				LastDisplayedVector.X, LastDisplayedVector.Y, LastDisplayedVector.Z);
		}
	}
	else if (TransformMode == EBlenderTransformMode::Rotate)
	{
		ModeStr = TEXT("ROTATE");
		ValueStr = FString::Printf(TEXT("%+.1f°"), LastDisplayedScalar);
	}
	else if (TransformMode == EBlenderTransformMode::Scale)
	{
		ModeStr = TEXT("SCALE");
		ValueStr = FString::Printf(TEXT("%.3fx"), LastDisplayedScalar);
	}

	// Constraint label & accent color
	FString AxisStr;
	State.AccentColor = BlenderViewModeInternal::ColorAccentNeutral;
	const TCHAR* SpaceStr = (ConstraintSpace == EBlenderConstraintSpace::Local) ? TEXT("Local") : TEXT("Global");

	switch (AxisConstraint)
	{
	case EBlenderAxisConstraint::AxisX:
		AxisStr = FString::Printf(TEXT(" [X · %s]"), SpaceStr);
		State.AccentColor = BlenderViewModeInternal::ColorAxisX;
		break;
	case EBlenderAxisConstraint::AxisY:
		AxisStr = FString::Printf(TEXT(" [Y · %s]"), SpaceStr);
		State.AccentColor = BlenderViewModeInternal::ColorAxisY;
		break;
	case EBlenderAxisConstraint::AxisZ:
		AxisStr = FString::Printf(TEXT(" [Z · %s]"), SpaceStr);
		State.AccentColor = BlenderViewModeInternal::ColorAxisZ;
		break;
	case EBlenderAxisConstraint::PlaneYZ:
		AxisStr = FString::Printf(TEXT(" [YZ Plane · %s]"), SpaceStr);
		State.AccentColor = BlenderViewModeInternal::ColorAxisX;
		break;
	case EBlenderAxisConstraint::PlaneXZ:
		AxisStr = FString::Printf(TEXT(" [XZ Plane · %s]"), SpaceStr);
		State.AccentColor = BlenderViewModeInternal::ColorAxisY;
		break;
	case EBlenderAxisConstraint::PlaneXY:
		AxisStr = FString::Printf(TEXT(" [XY Plane · %s]"), SpaceStr);
		State.AccentColor = BlenderViewModeInternal::ColorAxisZ;
		break;
	default:
		break;
	}

	State.HeaderText = FString::Printf(TEXT("%s%s   %s"), *ModeStr, *AxisStr, *ValueStr);
	if (TransformMode == EBlenderTransformMode::Translate)
	{
		if (IsMoveTargetSnapActive())
		{
			if (bHasActiveSnapTarget)
			{
				State.HeaderText += FString::Printf(TEXT("   [SNAP: %s]"), BlenderViewModeInternal::GetSnapKindLabel(ActiveSnapTargetKind));
			}
			else
			{
				State.HeaderText += bHasCustomSnapBase ? TEXT("   [SNAP READY]") : TEXT("   [PIVOT SNAP]");
			}
		}
		else
		{
			if (bHasCustomSnapBase && bCtrlHeldDuringTransform)
			{
				State.HeaderText += TEXT("   [SNAP PAUSED]");
			}
			if (NumericInput.IsEmpty() && FSnappingUtils::IsSnapToGridEnabled() && GEditor)
			{
				State.HeaderText += FString::Printf(TEXT("   [GRID %.4gcm]"), GEditor->GetGridSize());
			}
		}
	}
	else if (TransformMode == EBlenderTransformMode::Rotate)
	{
		if (bHasCustomSnapBase)
		{
			State.HeaderText += TEXT("   [TEMP PIVOT]");
		}
		if (IsRotateGridSnapActive() && GEditor)
		{
			const FRotator RotGrid = GEditor->GetRotGridSize();
			const float StepDeg = (RotGrid.Yaw > KINDA_SMALL_NUMBER) ? RotGrid.Yaw : RotGrid.Pitch;
			State.HeaderText += FString::Printf(TEXT("   [SNAP %.4g°]"), StepDeg);
		}
	}
	else if (TransformMode == EBlenderTransformMode::Scale)
	{
		if (bHasCustomSnapBase)
		{
			State.HeaderText += TEXT("   [TEMP PIVOT]");
		}
		if (IsScaleGridSnapActive() && GEditor)
		{
			State.HeaderText += FString::Printf(TEXT("   [SNAP %.4gx]"), GEditor->GetScaleGridSize());
		}
	}
	if (BlenderViewModeInternal::GMmbAxisPickState.bDragging)
	{
		State.HeaderText += BlenderViewModeInternal::GMmbAxisPickState.bPlaneMode
			? TEXT("   [PICK PLANE]")
			: TEXT("   [PICK AXIS]");
	}
	if (!NumericInput.IsEmpty())
	{
		State.HeaderText += FString::Printf(TEXT("   |   Input: %s"), *NumericInput);
	}

	if (TransformMode == EBlenderTransformMode::Translate && bHasCustomSnapBase)
	{
		State.SubText = FString::Printf(
			TEXT("%s/%s(Y)/%s Axis · %s Repick Base · Hold Ctrl Pause Snap · LMB/Enter Confirm · RMB/Esc Cancel"),
			*XKeyName, *YKeyName, *ZKeyName, *SnapBaseKeyName);
	}
	else if (TransformMode == EBlenderTransformMode::Translate)
	{
		State.SubText = FString::Printf(
			TEXT("%s/%s(Y)/%s Axis (2x Local) · Hold Ctrl Pivot Snap · %s Snap Base · 0-9 Value · LMB/Enter Confirm"),
			*XKeyName, *YKeyName, *ZKeyName, *SnapBaseKeyName);
	}
	else
	{
		State.SubText = FString::Printf(
			TEXT("%s/%s(Y)/%s Axis (2x Local) · Hold Ctrl Snap Step · %s Temp Pivot · 0-9 Value · LMB/Enter Confirm"),
			*XKeyName, *YKeyName, *ZKeyName, *SnapBaseKeyName);
	}

	// Helper to project an infinite 3D guide line through PivotWorld safely (clipped in front of camera near plane)
	FGeometry SurfaceGeom;
	const bool bHasSurfaceGeom = BlenderViewModeInternal::GetRenderSurfaceGeometry(TransformViewportClient, SurfaceGeom);
	const FVector2D ViewLocalSize = bHasSurfaceGeom ? SurfaceGeom.GetLocalSize() : FVector2D(1920.0, 1080.0);
	const double LineExtend = ViewLocalSize.Size() * 1.5;

	auto AddProjectedAxisLine = [&](const FVector& AxisDir, const FLinearColor& Color, float Thickness, bool bDashed)
	{
		const FVector ViewLoc = TransformViewportClient->GetViewLocation();
		const FVector ViewForward = TransformViewportClient->GetViewRotation().Vector();
		const bool bPersp = TransformViewportClient->IsPerspective();

		FVector P1 = PivotWorld - AxisDir * 500.0;
		FVector P2 = PivotWorld + AxisDir * 500.0;

		if (bPersp)
		{
			const FVector NearOrigin = ViewLoc + ViewForward * 10.0;
			const double D1 = FVector::DotProduct(P1 - NearOrigin, ViewForward);
			const double D2 = FVector::DotProduct(P2 - NearOrigin, ViewForward);
			if (D1 < 0.0 && D2 < 0.0)
			{
				return;
			}
			if (D1 < 0.0)
			{
				const double Alpha = (-D1) / FMath::Max(1e-4, D2 - D1);
				P1 = FMath::Lerp(P1, P2, Alpha);
			}
			else if (D2 < 0.0)
			{
				const double Alpha = (-D2) / FMath::Max(1e-4, D1 - D2);
				P2 = FMath::Lerp(P2, P1, Alpha);
			}
		}

		FVector2D S1, S2;
		if (ProjectWorldToOverlayLocal(TransformViewportClient, P1, S1) &&
			ProjectWorldToOverlayLocal(TransformViewportClient, P2, S2))
		{
			FVector2D Dir2D = S2 - S1;
			if (Dir2D.SizeSquared() > 0.25)
			{
				Dir2D.Normalize();
				FVector2D Pivot2D = (S1 + S2) * 0.5;
				ProjectWorldToOverlayLocal(TransformViewportClient, PivotWorld, Pivot2D);

				const FVector2D RawA = Pivot2D - Dir2D * LineExtend;
				const FVector2D RawB = Pivot2D + Dir2D * LineExtend;

				if (!bDashed)
				{
					FBlenderOverlayLine Line;
					Line.Start = RawA;
					Line.End = RawB;
					Line.Color = Color;
					Line.Thickness = Thickness;
					State.GuideLines.Add(Line);
				}
				else
				{
					FVector2D ClipA, ClipB;
					if (BlenderViewModeInternal::ClipLine2DToRect(RawA, RawB, ViewLocalSize, ClipA, ClipB))
					{
						const FVector2D SegVec = ClipB - ClipA;
						const double TotalLen = SegVec.Size();
						if (TotalLen >= 2.0)
						{
							const FVector2D StepDir = SegVec / TotalLen;
							constexpr double DashLen = 9.0;
							constexpr double GapLen = 6.0;
							constexpr double Step = DashLen + GapLen;
							for (double Pos = 0.0; Pos < TotalLen; Pos += Step)
							{
								const double EndPos = FMath::Min(TotalLen, Pos + DashLen);
								FBlenderOverlayLine Dash;
								Dash.Start = ClipA + StepDir * Pos;
								Dash.End = ClipA + StepDir * EndPos;
								Dash.Color = Color;
								Dash.Thickness = Thickness;
								State.GuideLines.Add(Dash);
							}
						}
					}
				}
			}
		}
	};

	if (BlenderViewModeInternal::GMmbAxisPickState.bDragging)
	{
		// Draw all 3 Global X/Y/Z guide axes: unselected axes as dashed guides, currently matched axis(es) highlighted solid
		const bool bHighlightX = (AxisConstraint == EBlenderAxisConstraint::AxisX || AxisConstraint == EBlenderAxisConstraint::PlaneXZ || AxisConstraint == EBlenderAxisConstraint::PlaneXY);
		const bool bHighlightY = (AxisConstraint == EBlenderAxisConstraint::AxisY || AxisConstraint == EBlenderAxisConstraint::PlaneYZ || AxisConstraint == EBlenderAxisConstraint::PlaneXY);
		const bool bHighlightZ = (AxisConstraint == EBlenderAxisConstraint::AxisZ || AxisConstraint == EBlenderAxisConstraint::PlaneYZ || AxisConstraint == EBlenderAxisConstraint::PlaneXZ);

		auto MakeGuideColor = [](const FLinearColor& Base, bool bActive) -> FLinearColor
		{
			return bActive
				? FLinearColor(Base.R, Base.G, Base.B, 0.96f)
				: FLinearColor(Base.R, Base.G, Base.B, 0.55f);
		};

		AddProjectedAxisLine(FVector::XAxisVector, MakeGuideColor(BlenderViewModeInternal::ColorAxisX, bHighlightX), bHighlightX ? 2.4f : 1.25f, !bHighlightX);
		AddProjectedAxisLine(FVector::YAxisVector, MakeGuideColor(BlenderViewModeInternal::ColorAxisY, bHighlightY), bHighlightY ? 2.4f : 1.25f, !bHighlightY);
		AddProjectedAxisLine(FVector::ZAxisVector, MakeGuideColor(BlenderViewModeInternal::ColorAxisZ, bHighlightZ), bHighlightZ ? 2.4f : 1.25f, !bHighlightZ);
	}
	else
	{
		switch (AxisConstraint)
		{
		case EBlenderAxisConstraint::AxisX:
			AddProjectedAxisLine(GetConstraintAxisWorld(EBlenderAxisConstraint::AxisX, ConstraintSpace), BlenderViewModeInternal::ColorAxisX, 1.8f, false);
			break;
		case EBlenderAxisConstraint::AxisY:
			AddProjectedAxisLine(GetConstraintAxisWorld(EBlenderAxisConstraint::AxisY, ConstraintSpace), BlenderViewModeInternal::ColorAxisY, 1.8f, false);
			break;
		case EBlenderAxisConstraint::AxisZ:
			AddProjectedAxisLine(GetConstraintAxisWorld(EBlenderAxisConstraint::AxisZ, ConstraintSpace), BlenderViewModeInternal::ColorAxisZ, 1.8f, false);
			break;
		case EBlenderAxisConstraint::PlaneYZ:
			AddProjectedAxisLine(GetConstraintAxisWorld(EBlenderAxisConstraint::AxisY, ConstraintSpace), BlenderViewModeInternal::ColorAxisY, 1.4f, false);
			AddProjectedAxisLine(GetConstraintAxisWorld(EBlenderAxisConstraint::AxisZ, ConstraintSpace), BlenderViewModeInternal::ColorAxisZ, 1.4f, false);
			break;
		case EBlenderAxisConstraint::PlaneXZ:
			AddProjectedAxisLine(GetConstraintAxisWorld(EBlenderAxisConstraint::AxisX, ConstraintSpace), BlenderViewModeInternal::ColorAxisX, 1.4f, false);
			AddProjectedAxisLine(GetConstraintAxisWorld(EBlenderAxisConstraint::AxisZ, ConstraintSpace), BlenderViewModeInternal::ColorAxisZ, 1.4f, false);
			break;
		case EBlenderAxisConstraint::PlaneXY:
			AddProjectedAxisLine(GetConstraintAxisWorld(EBlenderAxisConstraint::AxisX, ConstraintSpace), BlenderViewModeInternal::ColorAxisX, 1.4f, false);
			AddProjectedAxisLine(GetConstraintAxisWorld(EBlenderAxisConstraint::AxisY, ConstraintSpace), BlenderViewModeInternal::ColorAxisY, 1.4f, false);
			break;
		default:
			break;
		}
	}

	// Custom Snap Base / Temp Pivot & Move Snap Target markers (works for both G->B and G+Ctrl Pivot Snap)
	if (TransformMode == EBlenderTransformMode::Translate)
	{
		const FVector AnchorWorld = bHasCustomSnapBase ? SnapBaseWorld : PivotWorld;
		if (bHasCustomSnapBase || IsMoveTargetSnapActive())
		{
			const FVector MovedAnchorWorld = AnchorWorld + LastDisplayedVector;
			FVector2D MovedAnchorLocal;
			if (ProjectWorldToOverlayLocal(TransformViewportClient, MovedAnchorWorld, MovedAnchorLocal))
			{
				FBlenderOverlayMarker BaseMarker;
				BaseMarker.LocalPos = MovedAnchorLocal;
				BaseMarker.Color = BlenderViewModeInternal::ColorSnapBase;
				BaseMarker.Radius = 6.5f;
				BaseMarker.Shape = bHasCustomSnapBase ? BlenderViewModeInternal::GetSnapMarkerShape(SnapBaseKind) : EBlenderMarkerShape::Diamond;
				BaseMarker.Tag = bHasCustomSnapBase ? TEXT("BASE") : TEXT("PIVOT");
				State.Markers.Add(BaseMarker);
			}
		}

		if (IsMoveTargetSnapActive() && bHasActiveSnapTarget)
		{
			FVector2D TargetLocal;
			if (ProjectWorldToOverlayLocal(TransformViewportClient, ActiveSnapTargetWorld, TargetLocal))
			{
				FBlenderOverlayMarker TargetMarker;
				TargetMarker.LocalPos = TargetLocal;
				TargetMarker.Color = BlenderViewModeInternal::ColorSnapTarget;
				TargetMarker.Radius = 8.5f;
				TargetMarker.Shape = BlenderViewModeInternal::GetSnapMarkerShape(ActiveSnapTargetKind);
				TargetMarker.Tag = BlenderViewModeInternal::GetSnapKindShortTag(ActiveSnapTargetKind);
				State.Markers.Add(TargetMarker);

				FVector2D OrigAnchorLocal;
				if (ProjectWorldToOverlayLocal(TransformViewportClient, AnchorWorld, OrigAnchorLocal))
				{
					State.bHasTether = true;
					State.PivotLocalPos = OrigAnchorLocal;
					State.CursorLocalPos = TargetLocal;
				}
			}
		}
	}
	else if (bHasCustomSnapBase)
	{
		FVector2D PivotLocal;
		if (ProjectWorldToOverlayLocal(TransformViewportClient, PivotWorld, PivotLocal))
		{
			FBlenderOverlayMarker PivotMarker;
			PivotMarker.LocalPos = PivotLocal;
			PivotMarker.Color = BlenderViewModeInternal::ColorSnapBase;
			PivotMarker.Radius = 7.5f;
			PivotMarker.Shape = EBlenderMarkerShape::Diamond;
			PivotMarker.Tag = TEXT("PIVOT");
			State.Markers.Add(PivotMarker);
		}
	}

	// Pivot-to-cursor tether for Rotate & Scale
	if (TransformMode == EBlenderTransformMode::Rotate || TransformMode == EBlenderTransformMode::Scale)
	{
		FVector2D PivotLocal;
		if (bHasSurfaceGeom && ProjectWorldToOverlayLocal(TransformViewportClient, PivotWorld, PivotLocal))
		{
			State.bHasTether = true;
			State.PivotLocalPos = PivotLocal;
			State.CursorLocalPos = SurfaceGeom.AbsoluteToLocal(TransformLastScreenPos);
		}
	}

	OverlayWidget->UpdateState(State);
}

// ============================================================================
// IInputProcessor Event Handlers
// ============================================================================

bool FBlenderViewModeInputProcessor::HandleMouseButtonDownEvent(FSlateApplication& SlateApp, const FPointerEvent& MouseEvent)
{
	// While in modal G/R/S transform:
	// - Alt+LMB (Emulate 3-Button) or MMB enters live 3-axis auto-constrain picking (Shift = Plane exclusion)
	// - Plain LMB confirms (or confirms Snap Base when picking), RMB cancels
	if (TransformMode != EBlenderTransformMode::None)
	{
		const FKey Button = MouseEvent.GetEffectingButton();
		if (bPickingSnapBase)
		{
			if (Button == EKeys::LeftMouseButton)
			{
				ConfirmPickSnapBase(MouseEvent.GetScreenSpacePosition());
				return true;
			}
			if (Button == EKeys::RightMouseButton)
			{
				CancelPickSnapBase();
				return true;
			}
			return true;
		}

		const UBlenderViewModeSettings* Settings = GetDefault<UBlenderViewModeSettings>();
		const bool bAltLmbAxisPick = Settings && Settings->bEmulate3ButtonMouseWithAlt
			&& Button == EKeys::LeftMouseButton && MouseEvent.IsAltDown();
		const bool bMmbAxisPick = Settings && Settings->bEnableMiddleMouseNavigation
			&& Button == EKeys::MiddleMouseButton;

		if (bAltLmbAxisPick || bMmbAxisPick)
		{
			FVector2D CurPixel = TransformEffectivePixel;
			ScreenToViewportPixel(TransformViewportClient, MouseEvent.GetScreenSpacePosition(), CurPixel);

			auto& Pick = BlenderViewModeInternal::GMmbAxisPickState;
			Pick.bDragging = true;
			Pick.TriggerButton = Button;
			Pick.StartPixel = CurPixel;
			Pick.bDragged = false;
			Pick.bHadConstraintBefore = (AxisConstraint != EBlenderAxisConstraint::None);
			Pick.bPlaneMode = MouseEvent.IsShiftDown() && (TransformMode != EBlenderTransformMode::Rotate);

			// If no constraint yet and user already dragged mouse before pressing Alt+LMB/MMB, immediately snap to closest Global axis
			if (!Pick.bHadConstraintBefore)
			{
				const FVector2D InitDelta = CurPixel - TransformStartPixel;
				if (InitDelta.Size() >= 4.0)
				{
					const EBlenderAxisConstraint BestSingle = BlenderViewModeInternal::PickBestGlobalAxisFromDelta2D(
						TransformViewportClient, PivotWorld, InitDelta);
					ConstraintSpace = EBlenderConstraintSpace::Global;
					AxisConstraint = Pick.bPlaneMode
						? BlenderViewModeInternal::ToPlaneConstraint(BestSingle)
						: BestSingle;
					if (NumericInput.IsEmpty())
					{
						ApplyModalTransformFromState(/*bFinalCommit=*/false);
					}
				}
			}

			RefreshOverlay();
			return true;
		}

		if (Button == EKeys::LeftMouseButton)
		{
			ConfirmModalTransform();
			return true;
		}
		if (Button == EKeys::RightMouseButton)
		{
			CancelModalTransform();
			return true;
		}
		return true;
	}

	if (!Module.IsBlenderModeEnabled())
	{
		return false;
	}

	const EBlenderNavMode NavMode = DetermineNavMode(MouseEvent, /*bFromButtonDown=*/true);
	if (NavMode == EBlenderNavMode::None)
	{
		return false;
	}

	FEditorViewportClient* VC = FindViewportUnderCursor(SlateApp, MouseEvent.GetScreenSpacePosition(), /*bRequireViewportSurface=*/true);
	if (!VC || !IsModeEffectivelyActive(VC))
	{
		return false;
	}

	BeginNavigation(VC, NavMode, MouseEvent);
	return true;
}

bool FBlenderViewModeInputProcessor::HandleMouseMoveEvent(FSlateApplication& SlateApp, const FPointerEvent& MouseEvent)
{
	if (ActiveNavMode != EBlenderNavMode::None)
	{
		UpdateNavigation(MouseEvent);
		return true;
	}

	if (TransformMode != EBlenderTransformMode::None)
	{
		UpdateModalTransform(MouseEvent.GetScreenSpacePosition(), MouseEvent.IsShiftDown(), MouseEvent.IsControlDown());
		return true;
	}

	return false;
}

bool FBlenderViewModeInputProcessor::HandleMouseButtonUpEvent(FSlateApplication& SlateApp, const FPointerEvent& MouseEvent)
{
	if (TransformMode != EBlenderTransformMode::None &&
		BlenderViewModeInternal::GMmbAxisPickState.bDragging &&
		MouseEvent.GetEffectingButton() == BlenderViewModeInternal::GMmbAxisPickState.TriggerButton)
	{
		auto& Pick = BlenderViewModeInternal::GMmbAxisPickState;
		const bool bHadConstraintBefore = Pick.bHadConstraintBefore;
		const bool bDragged = Pick.bDragged;
		const bool bPlaneMode = Pick.bPlaneMode;
		Pick.Reset();

		if (bHadConstraintBefore && !bDragged)
		{
			// Clicking Alt+LMB / MMB without dragging while already constrained clears the axis lock
			AxisConstraint = EBlenderAxisConstraint::None;
			ConstraintSpace = EBlenderConstraintSpace::Global;
		}
		else if (!bHadConstraintBefore && !bDragged && AxisConstraint == EBlenderAxisConstraint::None)
		{
			// Clicking in place without prior motion picks the axis closest to Pivot -> Cursor direction
			FVector2D CurPixel = TransformEffectivePixel;
			ScreenToViewportPixel(TransformViewportClient, MouseEvent.GetScreenSpacePosition(), CurPixel);
			const FVector2D FromPivot = CurPixel - PivotPixel;
			if (FromPivot.Size() >= 4.0)
			{
				const EBlenderAxisConstraint BestSingle = BlenderViewModeInternal::PickBestGlobalAxisFromDelta2D(
					TransformViewportClient, PivotWorld, FromPivot);
				ConstraintSpace = EBlenderConstraintSpace::Global;
				AxisConstraint = bPlaneMode
					? BlenderViewModeInternal::ToPlaneConstraint(BestSingle)
					: BestSingle;
			}
		}

		if (NumericInput.IsEmpty())
		{
			ApplyModalTransformFromState(/*bFinalCommit=*/false);
		}
		RefreshOverlay();
		return true;
	}

	if (ActiveNavMode != EBlenderNavMode::None && MouseEvent.GetEffectingButton() == NavMouseButton)
	{
		EndNavigation();
		return true;
	}

	return false;
}

bool FBlenderViewModeInputProcessor::HandleMouseWheelOrGestureEvent(
	FSlateApplication& SlateApp,
	const FPointerEvent& InWheelEvent,
	const FPointerEvent* InGestureEvent)
{
	if (TransformMode != EBlenderTransformMode::None)
	{
		return true;
	}

	if (!Module.IsBlenderModeEnabled())
	{
		return false;
	}

	FEditorViewportClient* VC = FindViewportUnderCursor(SlateApp, InWheelEvent.GetScreenSpacePosition(), /*bRequireViewportSurface=*/true);
	if (!VC || !IsModeEffectivelyActive(VC))
	{
		return false;
	}

	ApplyWheelZoom(VC, InWheelEvent);
	return true;
}

bool FBlenderViewModeInputProcessor::HandleKeyDownEvent(FSlateApplication& SlateApp, const FKeyEvent& InKeyEvent)
{
	const FKey Key = InKeyEvent.GetKey();
	const UBlenderViewModeSettings* Settings = GetDefault<UBlenderViewModeSettings>();

	auto MatchesKey = [&Key](const FKey& ConfiguredKey) -> bool
	{
		return ConfiguredKey.IsValid() && Key == ConfiguredKey;
	};

	const FKey MoveKey = Settings ? Settings->MoveKey : EKeys::G;
	const FKey RotateKey = Settings ? Settings->RotateKey : EKeys::R;
	const FKey ScaleKey = Settings ? Settings->ScaleKey : EKeys::S;
	const FKey ConfirmKey = Settings ? Settings->ConfirmKey : EKeys::Enter;
	const FKey SecondaryConfirmKey = Settings ? Settings->SecondaryConfirmKey : EKeys::SpaceBar;
	const FKey CancelKey = Settings ? Settings->CancelKey : EKeys::Escape;

	auto MatchesChord = [&Key, &InKeyEvent](const FInputChord& Chord) -> bool
	{
		return Chord.IsValidChord()
			&& Key == Chord.Key
			&& InKeyEvent.IsControlDown() == Chord.NeedsControl()
			&& InKeyEvent.IsAltDown() == Chord.NeedsAlt()
			&& InKeyEvent.IsShiftDown() == Chord.NeedsShift()
			&& InKeyEvent.IsCommandDown() == Chord.NeedsCommand();
	};

	// Global toggle shortcuts (guarded: NEVER fire while holding mouse buttons, in text boxes, or during active nav/transform)
	const bool bSafeForToggleShortcut =
		Settings &&
		!InKeyEvent.IsRepeat() &&
		ActiveNavMode == EBlenderNavMode::None &&
		TransformMode == EBlenderTransformMode::None &&
		SlateApp.GetPressedMouseButtons().IsEmpty() &&
		!IsTextInputFocused(SlateApp);

	if (bSafeForToggleShortcut)
	{
		if (MatchesChord(Settings->ToggleModeShortcut) && FindActiveViewportForKeyboard(SlateApp) != nullptr)
		{
			Module.ToggleBlenderMode();
			return true;
		}
		if (MatchesChord(Settings->ToggleHideGizmoShortcut) && FindActiveViewportForKeyboard(SlateApp) != nullptr)
		{
			Module.ToggleHideGizmo();
			return true;
		}
	}

	// --- Active Modal Transform intercepts keys first ---
	if (TransformMode != EBlenderTransformMode::None)
	{
		if (InKeyEvent.IsRepeat() && Key != EKeys::BackSpace)
		{
			return true;
		}

		// Sub-mode: Picking Snap Base / Temp Pivot (B key)
		if (bPickingSnapBase)
		{
			if (MatchesKey(CancelKey) || (Settings && MatchesKey(Settings->SnapBaseKey)))
			{
				CancelPickSnapBase();
				return true;
			}
			if (MatchesKey(ConfirmKey) || MatchesKey(SecondaryConfirmKey))
			{
				ConfirmPickSnapBase(SlateApp.GetCursorPos());
				return true;
			}
			return true;
		}

		// Enter Snap Base / Temp Pivot picking (B key)
		if (Settings && MatchesKey(Settings->SnapBaseKey) &&
			!InKeyEvent.IsControlDown() && !InKeyEvent.IsAltDown() && !InKeyEvent.IsShiftDown())
		{
			BeginPickSnapBase(SlateApp.GetCursorPos());
			return true;
		}

		// Holding Ctrl during modal transform:
		// - G without B: activates Pivot -> Target snapping
		// - G after B: temporarily pauses Target snapping
		// - R / S: inverts UE native Rotation / Scale snap toggle
		if (Key == EKeys::LeftControl || Key == EKeys::RightControl)
		{
			bCtrlHeldDuringTransform = true;
			if (IsMoveTargetSnapActive() && IsEditorViewportValid(TransformViewportClient))
			{
				bHasActiveSnapTarget = ProbeSnapPoint(
					TransformViewportClient,
					SlateApp.GetCursorPos(),
					/*bIgnoreDraggedTargets=*/true,
					ActiveSnapTargetWorld,
					ActiveSnapTargetKind);
			}
			else
			{
				bHasActiveSnapTarget = false;
				ActiveSnapTargetKind = EBlenderSnapKind::None;
			}
			if (NumericInput.IsEmpty())
			{
				ApplyModalTransformFromState(/*bFinalCommit=*/false);
			}
			RefreshOverlay();
			return false;
		}

		// Confirm / Cancel
		if (MatchesKey(ConfirmKey) || MatchesKey(SecondaryConfirmKey))
		{
			ConfirmModalTransform();
			return true;
		}
		if (MatchesKey(CancelKey))
		{
			CancelModalTransform();
			return true;
		}

		// Direct numeric input
		if (!InKeyEvent.IsControlDown() && !InKeyEvent.IsAltDown() && TryHandleNumericKey(Key))
		{
			return true;
		}

		// Axis & Plane constraints (AxisX / AxisY or SecondaryAxisY / AxisZ + Shift plane lock + ClearConstraint)
		if (Settings && !InKeyEvent.IsControlDown() && !InKeyEvent.IsAltDown())
		{
			const bool bShift = InKeyEvent.IsShiftDown();
			if (MatchesKey(Settings->AxisXKey))
			{
				ToggleAxisConstraint(EBlenderAxisConstraint::AxisX, bShift);
				return true;
			}
			if (MatchesKey(Settings->AxisYKey) || MatchesKey(Settings->SecondaryAxisYKey))
			{
				ToggleAxisConstraint(EBlenderAxisConstraint::AxisY, bShift);
				return true;
			}
			if (MatchesKey(Settings->AxisZKey))
			{
				ToggleAxisConstraint(EBlenderAxisConstraint::AxisZ, bShift);
				return true;
			}
			if (MatchesKey(Settings->ClearConstraintKey) && !bShift)
			{
				ClearAxisConstraint();
				return true;
			}
		}

		// Switch modal mode on the fly (MoveKey / RotateKey / ScaleKey)
		if (!InKeyEvent.IsControlDown() && !InKeyEvent.IsAltDown() && !InKeyEvent.IsShiftDown())
		{
			if (MatchesKey(MoveKey))   { SwitchModalTransformMode(EBlenderTransformMode::Translate); return true; }
			if (MatchesKey(RotateKey)) { SwitchModalTransformMode(EBlenderTransformMode::Rotate); return true; }
			if (MatchesKey(ScaleKey))  { SwitchModalTransformMode(EBlenderTransformMode::Scale); return true; }
		}

		// Allow modifier keys to pass through so Shift precision stays tracked cleanly
		if (Key == EKeys::LeftShift || Key == EKeys::RightShift ||
			Key == EKeys::LeftControl || Key == EKeys::RightControl ||
			Key == EKeys::LeftAlt || Key == EKeys::RightAlt)
		{
			return false;
		}

		// Swallow stray keys during modal transform
		return true;
	}

	// --- Idle state: start Modal Transform or execute Clear Transform ---
	if (!Module.IsBlenderModeEnabled() || !Settings || !Settings->bEnableModalTransforms)
	{
		return false;
	}

	if (InKeyEvent.IsRepeat() || ActiveNavMode != EBlenderNavMode::None || IsTextInputFocused(SlateApp))
	{
		return false;
	}

	const bool bAlt = InKeyEvent.IsAltDown();
	const bool bCtrl = InKeyEvent.IsControlDown();
	const bool bShift = InKeyEvent.IsShiftDown();

	// Alt + Move/Rotate/Scale -> Clear Location / Rotation / Scale
	if (Settings->bEnableAltClearTransform && bAlt && !bCtrl && !bShift &&
		(MatchesKey(MoveKey) || MatchesKey(RotateKey) || MatchesKey(ScaleKey)))
	{
		FEditorViewportClient* VC = FindActiveViewportForKeyboard(SlateApp);
		if (VC && IsModeEffectivelyActive(VC))
		{
			EBlenderTransformMode ClearMode = EBlenderTransformMode::Translate;
			if (MatchesKey(RotateKey)) ClearMode = EBlenderTransformMode::Rotate;
			else if (MatchesKey(ScaleKey)) ClearMode = EBlenderTransformMode::Scale;

			if (ExecuteClearTransform(VC, ClearMode))
			{
				return true;
			}
		}
		return false;
	}

	// Plain Move/Rotate/Scale -> Start Modal Transform
	if (!bAlt && !bCtrl && !bShift &&
		(MatchesKey(MoveKey) || MatchesKey(RotateKey) || MatchesKey(ScaleKey)))
	{
		FEditorViewportClient* VC = FindActiveViewportForKeyboard(SlateApp);
		if (VC && IsModeEffectivelyActive(VC))
		{
			EBlenderTransformMode TargetMode = EBlenderTransformMode::Translate;
			if (MatchesKey(RotateKey)) TargetMode = EBlenderTransformMode::Rotate;
			else if (MatchesKey(ScaleKey)) TargetMode = EBlenderTransformMode::Scale;

			if (BeginModalTransform(VC, TargetMode, SlateApp.GetCursorPos()))
			{
				return true;
			}
		}
	}

	return false;
}

bool FBlenderViewModeInputProcessor::HandleKeyUpEvent(FSlateApplication& SlateApp, const FKeyEvent& InKeyEvent)
{
	const FKey Key = InKeyEvent.GetKey();

	// Releasing Ctrl during modal transform immediately updates target / angle / scale snap
	if (TransformMode != EBlenderTransformMode::None && !bPickingSnapBase &&
		(Key == EKeys::LeftControl || Key == EKeys::RightControl))
	{
		bCtrlHeldDuringTransform = false;
		if (IsMoveTargetSnapActive() && IsEditorViewportValid(TransformViewportClient))
		{
			bHasActiveSnapTarget = ProbeSnapPoint(
				TransformViewportClient,
				SlateApp.GetCursorPos(),
				/*bIgnoreDraggedTargets=*/true,
				ActiveSnapTargetWorld,
				ActiveSnapTargetKind);
		}
		else
		{
			bHasActiveSnapTarget = false;
			ActiveSnapTargetKind = EBlenderSnapKind::None;
		}
		if (NumericInput.IsEmpty())
		{
			ApplyModalTransformFromState(/*bFinalCommit=*/false);
		}
		RefreshOverlay();
		return false;
	}

	// If Alt was released while Alt+LMB navigation was active, end navigation cleanly
	if (ActiveNavMode != EBlenderNavMode::None && NavMouseButton == EKeys::LeftMouseButton)
	{
		if (Key == EKeys::LeftAlt || Key == EKeys::RightAlt)
		{
			EndNavigation();
			return false;
		}
	}
	return false;
}

#undef LOCTEXT_NAMESPACE
