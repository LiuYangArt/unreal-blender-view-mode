#include "BlenderViewModeInputProcessor.h"

#include "BlenderViewModeSettings.h"
#include "BlenderViewportOverlay.h"
#include "UnrealBlenderViewModeModule.h"

#include "Components/SceneComponent.h"
#include "ControlRig.h"
#include "EditMode/ControlRigEditMode.h"
#include "Editor.h"
#include "EditorModeManager.h"
#include "EditorViewportClient.h"
#include "Engine/Selection.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/Actor.h"
#include "Layout/WidgetPath.h"
#include "IControlRigObjectBinding.h"
#include "LevelEditorViewport.h"
#include "Rigs/RigHierarchy.h"
#include "Units/Execution/RigUnit_BeginExecution.h"
#include "SceneView.h"
#include "SEditorViewport.h"
#include "ScopedTransaction.h"
#include "UnrealClient.h"
#include "Widgets/SViewport.h"
#include "Widgets/SWindow.h"

#define LOCTEXT_NAMESPACE "FBlenderViewModeInputProcessor"

namespace BlenderViewModeInternal
{
	static const FLinearColor ColorAxisX(0.95f, 0.25f, 0.28f, 0.90f);
	static const FLinearColor ColorAxisY(0.32f, 0.85f, 0.35f, 0.90f);
	static const FLinearColor ColorAxisZ(0.28f, 0.58f, 0.98f, 0.90f);
	static const FLinearColor ColorAccentNeutral(0.95f, 0.56f, 0.16f, 1.0f);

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
	TSharedPtr<SEditorViewport> EditorViewport = VC->GetEditorViewportWidget();
	if (!EditorViewport.IsValid())
	{
		return false;
	}

	const FGeometry& Geom = EditorViewport->GetTickSpaceGeometry();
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
	TSharedPtr<SEditorViewport> EditorViewport = VC->GetEditorViewportWidget();
	if (!EditorViewport.IsValid())
	{
		return false;
	}

	const FGeometry& Geom = EditorViewport->GetTickSpaceGeometry();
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
		NavAccumYawDeg += Delta.X * static_cast<double>(Settings->OrbitSensitivity);
		NavAccumPitchDeg -= Delta.Y * static_cast<double>(Settings->OrbitSensitivity);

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
				Snap.ControlType = Rig->GetHierarchy()->GetControlSettingsTopology(ControlElem).ControlType;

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
	LastDisplayedScalar = 0.0;
	LastDisplayedVector = FVector::ZeroVector;

	TransformLastScreenPos = CursorScreenPos;
	ScreenToViewportPixel(VC, CursorScreenPos, TransformStartPixel);
	TransformEffectivePixel = TransformStartPixel;

	// Project pivot to pixel space for Rotate/Scale angle & distance tracking
	FVector2D PivotLocal;
	PivotPixel = TransformStartPixel;
	if (ProjectWorldToOverlayLocal(VC, PivotWorld, PivotLocal))
	{
		if (TSharedPtr<SEditorViewport> EditorViewport = VC->GetEditorViewportWidget())
		{
			const FVector2D LocalSize = EditorViewport->GetTickSpaceGeometry().GetLocalSize();
			const FIntPoint ViewportSize = VC->Viewport->GetSizeXY();
			if (LocalSize.X > KINDA_SMALL_NUMBER && LocalSize.Y > KINDA_SMALL_NUMBER)
			{
				PivotPixel.X = PivotLocal.X * (static_cast<double>(ViewportSize.X) / LocalSize.X);
				PivotPixel.Y = PivotLocal.Y * (static_cast<double>(ViewportSize.Y) / LocalSize.Y);
			}
		}
	}

	const FVector2D StartVec = TransformStartPixel - PivotPixel;
	LastCursorAngleRad = FMath::Atan2(StartVec.Y, StartVec.X);
	AccumulatedAngleRad = 0.0;
	StartScaleDist = FMath::Max(25.0, StartVec.Size());
	AccumulatedScaleDist = StartScaleDist;

	AttachOverlay(VC);
	RefreshOverlay();
	return true;
}

void FBlenderViewModeInputProcessor::SwitchModalTransformMode(EBlenderTransformMode NewMode)
{
	if (TransformMode == NewMode || NewMode == EBlenderTransformMode::None)
	{
		return;
	}

	TransformMode = NewMode;
	NumericInput.Reset();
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

void FBlenderViewModeInputProcessor::UpdateModalTransform(const FVector2D& CursorScreenPos, bool bShiftHeld)
{
	if (!IsEditorViewportValid(TransformViewportClient))
	{
		CancelModalTransform();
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

	if (NumericInput.IsEmpty())
	{
		ApplyModalTransformFromState(/*bFinalCommit=*/false);
	}
	RefreshOverlay();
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
		if (AxisConstraint == EBlenderAxisConstraint::AxisX ||
			AxisConstraint == EBlenderAxisConstraint::AxisY ||
			AxisConstraint == EBlenderAxisConstraint::AxisZ)
		{
			return GetConstraintAxisWorld(AxisConstraint, ConstraintSpace) * NumericVal;
		}
		if (AxisConstraint == EBlenderAxisConstraint::PlaneYZ)
		{
			return GetConstraintAxisWorld(EBlenderAxisConstraint::AxisY, ConstraintSpace) * NumericVal;
		}
		if (AxisConstraint == EBlenderAxisConstraint::PlaneXZ)
		{
			return GetConstraintAxisWorld(EBlenderAxisConstraint::AxisX, ConstraintSpace) * NumericVal;
		}
		if (AxisConstraint == EBlenderAxisConstraint::PlaneXY)
		{
			return GetConstraintAxisWorld(EBlenderAxisConstraint::AxisX, ConstraintSpace) * NumericVal;
		}
		return ViewRight * NumericVal;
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
		return CamPlaneDelta;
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
			return AxisDir * (S1 - S0);
		}
		// Grazing-angle fallback: project screen-plane delta onto axis
		return AxisDir * FVector::DotProduct(CamPlaneDelta, AxisDir);
	}

	// Plane constraint (PlaneYZ / PlaneXZ / PlaneXY)
	const FVector ExcludedNormal = GetConstraintAxisWorld(AxisConstraint, ConstraintSpace);
	FVector StartPlaneHit = PivotWorld, CurPlaneHit = PivotWorld;
	if (FMath::Abs(FVector::DotProduct(ViewForward, ExcludedNormal)) > 0.12 &&
		BlenderViewModeInternal::IntersectRayWithPlane(StartOrigin, StartDir, PivotWorld, ExcludedNormal, bPerspective, StartPlaneHit) &&
		BlenderViewModeInternal::IntersectRayWithPlane(CurOrigin, CurDir, PivotWorld, ExcludedNormal, bPerspective, CurPlaneHit))
	{
		return CurPlaneHit - StartPlaneHit;
	}

	// Edge-on fallback: project screen-plane delta onto the constraint plane
	return CamPlaneDelta - ExcludedNormal * FVector::DotProduct(CamPlaneDelta, ExcludedNormal);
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
		OutAngleDeg = NumericVal;
		return;
	}

	// Match screen clockwise drag with visual rotation around the chosen axis
	const double FacingSign = (FVector::DotProduct(OutAxisWorld, ViewForward) >= 0.0) ? 1.0 : -1.0;
	OutAngleDeg = FMath::RadiansToDegrees(AccumulatedAngleRad) * FacingSign;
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
		double NumericVal = 0.0;
		LastDisplayedScalar = TryParseNumericValue(NumericVal)
			? NumericVal
			: FMath::Clamp(AccumulatedScaleDist / FMath::Max(25.0, StartScaleDist), 0.01, 100.0);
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
	const FString YKeyName = Settings ? Settings->AxisYKey.GetFName().ToString() : TEXT("V");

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
	if (!NumericInput.IsEmpty())
	{
		State.HeaderText += FString::Printf(TEXT("   |   Input: %s"), *NumericInput);
	}

	State.SubText = FString::Printf(
		TEXT("X / %s(Y) / Z Axis (2x Local) · Shift+Axis Plane · 0-9 Value · LMB/Enter Confirm · RMB/Esc Cancel"),
		*YKeyName);

	// Helper to project an infinite 3D guide line through PivotWorld safely (clipped in front of camera near plane)
	TSharedPtr<SEditorViewport> Host = TransformViewportClient->GetEditorViewportWidget();
	const FVector2D ViewLocalSize = Host.IsValid() ? Host->GetTickSpaceGeometry().GetLocalSize() : FVector2D(1920.0, 1080.0);
	const double LineExtend = ViewLocalSize.Size() * 1.5;

	auto AddProjectedAxisLine = [&](const FVector& AxisDir, const FLinearColor& Color, float Thickness)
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

				FBlenderOverlayLine Line;
				Line.Start = Pivot2D - Dir2D * LineExtend;
				Line.End = Pivot2D + Dir2D * LineExtend;
				Line.Color = Color;
				Line.Thickness = Thickness;
				State.GuideLines.Add(Line);
			}
		}
	};

	switch (AxisConstraint)
	{
	case EBlenderAxisConstraint::AxisX:
		AddProjectedAxisLine(GetConstraintAxisWorld(EBlenderAxisConstraint::AxisX, ConstraintSpace), BlenderViewModeInternal::ColorAxisX, 1.8f);
		break;
	case EBlenderAxisConstraint::AxisY:
		AddProjectedAxisLine(GetConstraintAxisWorld(EBlenderAxisConstraint::AxisY, ConstraintSpace), BlenderViewModeInternal::ColorAxisY, 1.8f);
		break;
	case EBlenderAxisConstraint::AxisZ:
		AddProjectedAxisLine(GetConstraintAxisWorld(EBlenderAxisConstraint::AxisZ, ConstraintSpace), BlenderViewModeInternal::ColorAxisZ, 1.8f);
		break;
	case EBlenderAxisConstraint::PlaneYZ:
		AddProjectedAxisLine(GetConstraintAxisWorld(EBlenderAxisConstraint::AxisY, ConstraintSpace), BlenderViewModeInternal::ColorAxisY, 1.4f);
		AddProjectedAxisLine(GetConstraintAxisWorld(EBlenderAxisConstraint::AxisZ, ConstraintSpace), BlenderViewModeInternal::ColorAxisZ, 1.4f);
		break;
	case EBlenderAxisConstraint::PlaneXZ:
		AddProjectedAxisLine(GetConstraintAxisWorld(EBlenderAxisConstraint::AxisX, ConstraintSpace), BlenderViewModeInternal::ColorAxisX, 1.4f);
		AddProjectedAxisLine(GetConstraintAxisWorld(EBlenderAxisConstraint::AxisZ, ConstraintSpace), BlenderViewModeInternal::ColorAxisZ, 1.4f);
		break;
	case EBlenderAxisConstraint::PlaneXY:
		AddProjectedAxisLine(GetConstraintAxisWorld(EBlenderAxisConstraint::AxisX, ConstraintSpace), BlenderViewModeInternal::ColorAxisX, 1.4f);
		AddProjectedAxisLine(GetConstraintAxisWorld(EBlenderAxisConstraint::AxisY, ConstraintSpace), BlenderViewModeInternal::ColorAxisY, 1.4f);
		break;
	default:
		break;
	}

	// Pivot-to-cursor tether for Rotate & Scale
	if (TransformMode == EBlenderTransformMode::Rotate || TransformMode == EBlenderTransformMode::Scale)
	{
		FVector2D PivotLocal;
		if (Host.IsValid() && ProjectWorldToOverlayLocal(TransformViewportClient, PivotWorld, PivotLocal))
		{
			State.bHasTether = true;
			State.PivotLocalPos = PivotLocal;
			State.CursorLocalPos = Host->GetTickSpaceGeometry().AbsoluteToLocal(TransformLastScreenPos);
		}
	}

	OverlayWidget->UpdateState(State);
}

// ============================================================================
// IInputProcessor Event Handlers
// ============================================================================

bool FBlenderViewModeInputProcessor::HandleMouseButtonDownEvent(FSlateApplication& SlateApp, const FPointerEvent& MouseEvent)
{
	// While in modal G/R/S transform: LMB confirms, RMB cancels
	if (TransformMode != EBlenderTransformMode::None)
	{
		const FKey Button = MouseEvent.GetEffectingButton();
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
		UpdateModalTransform(MouseEvent.GetScreenSpacePosition(), MouseEvent.IsShiftDown());
		return true;
	}

	return false;
}

bool FBlenderViewModeInputProcessor::HandleMouseButtonUpEvent(FSlateApplication& SlateApp, const FPointerEvent& MouseEvent)
{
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

	// Optional global toggle shortcut (works even when mode is currently off, outside text boxes)
	if (Settings && Settings->ToggleModeKey.IsValid() && Key == Settings->ToggleModeKey && !InKeyEvent.IsRepeat())
	{
		if (!IsTextInputFocused(SlateApp) && FindActiveViewportForKeyboard(SlateApp) != nullptr)
		{
			Module.ToggleBlenderMode();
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

		// Confirm / Cancel
		if (Key == EKeys::Enter || Key == EKeys::SpaceBar)
		{
			ConfirmModalTransform();
			return true;
		}
		if (Key == EKeys::Escape)
		{
			CancelModalTransform();
			return true;
		}

		// Direct numeric input
		if (!InKeyEvent.IsControlDown() && !InKeyEvent.IsAltDown() && TryHandleNumericKey(Key))
		{
			return true;
		}

		// Axis & Plane constraints (X / V(Y) / Z + Shift plane lock + C clear)
		if (Settings && !InKeyEvent.IsControlDown() && !InKeyEvent.IsAltDown())
		{
			const bool bShift = InKeyEvent.IsShiftDown();
			if (Key == Settings->AxisXKey)
			{
				ToggleAxisConstraint(EBlenderAxisConstraint::AxisX, bShift);
				return true;
			}
			if (Key == Settings->AxisYKey || (bShift && Settings->SecondaryAxisYKey.IsValid() && Key == Settings->SecondaryAxisYKey))
			{
				ToggleAxisConstraint(EBlenderAxisConstraint::AxisY, bShift);
				return true;
			}
			if (Key == Settings->AxisZKey)
			{
				ToggleAxisConstraint(EBlenderAxisConstraint::AxisZ, bShift);
				return true;
			}
			if (Settings->ClearConstraintKey.IsValid() && Key == Settings->ClearConstraintKey && !bShift)
			{
				ClearAxisConstraint();
				return true;
			}
		}

		// Switch modal mode on the fly (G / R / S)
		if (!InKeyEvent.IsControlDown() && !InKeyEvent.IsAltDown() && !InKeyEvent.IsShiftDown())
		{
			if (Key == EKeys::G) { SwitchModalTransformMode(EBlenderTransformMode::Translate); return true; }
			if (Key == EKeys::R) { SwitchModalTransformMode(EBlenderTransformMode::Rotate); return true; }
			if (Key == EKeys::S) { SwitchModalTransformMode(EBlenderTransformMode::Scale); return true; }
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

	// Alt + G / R / S -> Clear Location / Rotation / Scale
	if (bAlt && !bCtrl && !bShift && (Key == EKeys::G || Key == EKeys::R || Key == EKeys::S))
	{
		FEditorViewportClient* VC = FindActiveViewportForKeyboard(SlateApp);
		if (VC && IsModeEffectivelyActive(VC))
		{
			EBlenderTransformMode ClearMode = EBlenderTransformMode::Translate;
			if (Key == EKeys::R) ClearMode = EBlenderTransformMode::Rotate;
			else if (Key == EKeys::S) ClearMode = EBlenderTransformMode::Scale;

			if (ExecuteClearTransform(VC, ClearMode))
			{
				return true;
			}
		}
		return false;
	}

	// Plain G / R / S -> Start Modal Transform
	if (!bAlt && !bCtrl && !bShift && (Key == EKeys::G || Key == EKeys::R || Key == EKeys::S))
	{
		FEditorViewportClient* VC = FindActiveViewportForKeyboard(SlateApp);
		if (VC && IsModeEffectivelyActive(VC))
		{
			EBlenderTransformMode TargetMode = EBlenderTransformMode::Translate;
			if (Key == EKeys::R) TargetMode = EBlenderTransformMode::Rotate;
			else if (Key == EKeys::S) TargetMode = EBlenderTransformMode::Scale;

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
	// If Alt was released while Alt+LMB navigation was active, end navigation cleanly
	if (ActiveNavMode != EBlenderNavMode::None && NavMouseButton == EKeys::LeftMouseButton)
	{
		const FKey Key = InKeyEvent.GetKey();
		if (Key == EKeys::LeftAlt || Key == EKeys::RightAlt)
		{
			EndNavigation();
			return false;
		}
	}
	return false;
}

#undef LOCTEXT_NAMESPACE
