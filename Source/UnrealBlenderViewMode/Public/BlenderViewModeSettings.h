#pragma once

#include "CoreMinimal.h"
#include "Engine/DeveloperSettings.h"
#include "Framework/Commands/InputChord.h"
#include "InputCoreTypes.h"
#include "BlenderViewModeSettings.generated.h"

UCLASS(Config = EditorPerProjectUserSettings, DefaultConfig, meta = (DisplayName = "Blender View Mode"))
class UNREALBLENDERVIEWMODE_API UBlenderViewModeSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	UBlenderViewModeSettings();

	virtual FName GetContainerName() const override { return TEXT("Editor"); }
	virtual FName GetCategoryName() const override { return TEXT("Plugins"); }
	virtual FName GetSectionName() const override { return TEXT("BlenderViewMode"); }

	/** Whether Blender View Mode starts enabled when the editor launches. */
	UPROPERTY(EditAnywhere, Config, Category = "General")
	bool bEnabledByDefault = false;

	/** If true, Blender View Mode only intercepts input while Animation Mode (Control Rig) is active. */
	UPROPERTY(EditAnywhere, Config, Category = "General")
	bool bOnlyActiveInAnimationMode = false;

	/** Hide the UE transform gizmo while Blender View Mode is active (keeps Control Rig shapes visible and selectable). */
	UPROPERTY(EditAnywhere, Config, Category = "General")
	bool bHideGizmoWhenEnabled = true;

	/** Shortcut chord to toggle Blender View Mode from a 3D viewport (default Alt+W; ignored while holding mouse buttons or typing in text fields). */
	UPROPERTY(EditAnywhere, Config, Category = "General|Keys")
	FInputChord ToggleModeShortcut = FInputChord(EKeys::W, EModifierKey::Alt);

	/** Optional shortcut chord to toggle Hide Gizmo from a 3D viewport. Default: None (use toolbar button). */
	UPROPERTY(EditAnywhere, Config, Category = "General|Keys")
	FInputChord ToggleHideGizmoShortcut;

	// --- Navigation ---

	/** Enable Blender-style viewport navigation (Orbit / Pan / Zoom). */
	UPROPERTY(EditAnywhere, Config, Category = "Navigation")
	bool bEnableBlenderNavigation = true;

	/** Emulate 3-Button Mouse with Alt: Alt+LMB Orbit, Alt+Shift+LMB Pan, Alt+Ctrl+LMB Zoom. */
	UPROPERTY(EditAnywhere, Config, Category = "Navigation")
	bool bEmulate3ButtonMouseWithAlt = true;

	/** Also support standard Middle Mouse navigation: MMB Orbit, Shift+MMB Pan, Ctrl+MMB Zoom. */
	UPROPERTY(EditAnywhere, Config, Category = "Navigation")
	bool bEnableMiddleMouseNavigation = true;

	/** Probe scene geometry under the cursor on navigation start (Blender Auto Depth). */
	UPROPERTY(EditAnywhere, Config, Category = "Navigation")
	bool bAutoDepth = true;

	/** Invert vertical mouse drag direction for Ctrl+Drag dolly zoom (true = drag down zooms in, matching Blender Invert Mouse Zoom). */
	UPROPERTY(EditAnywhere, Config, Category = "Navigation")
	bool bInvertMouseZoom = true;

	/** Invert mouse wheel zoom direction. */
	UPROPERTY(EditAnywhere, Config, Category = "Navigation")
	bool bInvertWheelZoom = false;

	/** Invert horizontal orbit drag direction. */
	UPROPERTY(EditAnywhere, Config, Category = "Navigation")
	bool bInvertOrbitX = false;

	/** Invert vertical orbit drag direction. */
	UPROPERTY(EditAnywhere, Config, Category = "Navigation")
	bool bInvertOrbitY = false;

	/** Turntable orbit sensitivity in degrees per pixel. */
	UPROPERTY(EditAnywhere, Config, Category = "Navigation", meta = (ClampMin = "0.05", ClampMax = "2.0"))
	float OrbitSensitivity = 0.35f;

	/** Pan speed multiplier. */
	UPROPERTY(EditAnywhere, Config, Category = "Navigation", meta = (ClampMin = "0.1", ClampMax = "5.0"))
	float PanSensitivity = 1.0f;

	/** Drag zoom speed multiplier. */
	UPROPERTY(EditAnywhere, Config, Category = "Navigation", meta = (ClampMin = "0.001", ClampMax = "0.05"))
	float DragZoomSensitivity = 0.008f;

	/** Mouse wheel zoom step factor (percentage closer/farther per notch). */
	UPROPERTY(EditAnywhere, Config, Category = "Navigation", meta = (ClampMin = "0.02", ClampMax = "0.5"))
	float WheelZoomStep = 0.14f;

	// --- Modal Transform ---

	/** Enable Blender-style modal Move / Rotate / Scale transforms. */
	UPROPERTY(EditAnywhere, Config, Category = "Transform")
	bool bEnableModalTransforms = true;

	/** Enable Alt + Move/Rotate/Scale to reset Location / Rotation / Scale. */
	UPROPERTY(EditAnywhere, Config, Category = "Transform")
	bool bEnableAltClearTransform = true;

	/** Key to start modal Move (and Alt+MoveKey to clear location). */
	UPROPERTY(EditAnywhere, Config, Category = "Transform|Keys")
	FKey MoveKey = EKeys::G;

	/** Key to start modal Rotate (and Alt+RotateKey to clear rotation). */
	UPROPERTY(EditAnywhere, Config, Category = "Transform|Keys")
	FKey RotateKey = EKeys::R;

	/** Key to start modal Scale (and Alt+ScaleKey to clear scale). */
	UPROPERTY(EditAnywhere, Config, Category = "Transform|Keys")
	FKey ScaleKey = EKeys::S;

	/** Key to lock/toggle X axis during modal transform. */
	UPROPERTY(EditAnywhere, Config, Category = "Transform|Keys")
	FKey AxisXKey = EKeys::X;

	/** Primary key to lock/toggle Y axis during modal transform (default V; SecondaryAxisYKey also accepts Y). */
	UPROPERTY(EditAnywhere, Config, Category = "Transform|Keys")
	FKey AxisYKey = EKeys::V;

	/** Secondary Y axis key accepted for both single-axis and Shift+plane locking (clear to None if unused). */
	UPROPERTY(EditAnywhere, Config, Category = "Transform|Keys")
	FKey SecondaryAxisYKey = EKeys::Y;

	/** Key to lock/toggle Z axis during modal transform. */
	UPROPERTY(EditAnywhere, Config, Category = "Transform|Keys")
	FKey AxisZKey = EKeys::Z;

	/** Key to clear active axis constraint during modal transform. */
	UPROPERTY(EditAnywhere, Config, Category = "Transform|Keys")
	FKey ClearConstraintKey = EKeys::C;

	/** Key to pick a dynamic Snap Base / temporary Pivot during modal transform (Blender Set Snap Base). */
	UPROPERTY(EditAnywhere, Config, Category = "Transform|Keys")
	FKey SnapBaseKey = EKeys::B;

	/** Primary keyboard key to confirm an active modal transform (LMB always confirms). */
	UPROPERTY(EditAnywhere, Config, Category = "Transform|Keys")
	FKey ConfirmKey = EKeys::Enter;

	/** Secondary keyboard key to confirm an active modal transform (clear to None if unused). */
	UPROPERTY(EditAnywhere, Config, Category = "Transform|Keys")
	FKey SecondaryConfirmKey = EKeys::SpaceBar;

	/** Keyboard key to cancel an active modal transform (RMB always cancels). */
	UPROPERTY(EditAnywhere, Config, Category = "Transform|Keys")
	FKey CancelKey = EKeys::Escape;

	/** Screen-space pixel radius within which vertices, edge centers, edges, and controls snap during B-key picking and Move target snapping. */
	UPROPERTY(EditAnywhere, Config, Category = "Transform|Snap", meta = (ClampMin = "6.0", ClampMax = "64.0"))
	float SnapVertexPixelRadius = 24.0f;

	/** Snap to mesh vertices (StaticMesh corners/vertices and SkeletalMesh skinned vertices). */
	UPROPERTY(EditAnywhere, Config, Category = "Transform|Snap")
	bool bSnapToVertex = true;

	/** Snap to mesh edges (filtered to real/sharp/boundary edges, skipping coplanar quad diagonals). */
	UPROPERTY(EditAnywhere, Config, Category = "Transform|Snap")
	bool bSnapToEdge = true;

	/** Snap to midpoints of mesh edges (Edge Center). */
	UPROPERTY(EditAnywhere, Config, Category = "Transform|Snap")
	bool bSnapToEdgeCenter = true;

	/** Snap to mesh faces / surfaces via complex ray trace. */
	UPROPERTY(EditAnywhere, Config, Category = "Transform|Snap")
	bool bSnapToFace = true;

	/** Snap to Control Rig control centers in Animation Mode. */
	UPROPERTY(EditAnywhere, Config, Category = "Transform|Snap")
	bool bSnapToControlRig = true;

	/** Pass through and ignore Mesh Decals (Deferred Decal domain) and translucent/additive meshes during snapping (selected objects remain snappable to themselves when picking B snap base). */
	UPROPERTY(EditAnywhere, Config, Category = "Transform|Snap")
	bool bIgnoreTranslucentAndDecalsWhenSnapping = true;

	/** Snap only to oriented bounding boxes (8 corners, 12 edges, 12 edge centers, 6 faces) that rotate with each object/instance (uses per-instance/per-component OBB inside PackedLevelActor/LevelInstance). */
	UPROPERTY(EditAnywhere, Config, Category = "Transform|Snap")
	bool bSnapToBoundingBox = false;

	/** Precision multiplier when holding Shift during modal transform. */
	UPROPERTY(EditAnywhere, Config, Category = "Transform", meta = (ClampMin = "0.01", ClampMax = "0.5"))
	float PrecisionMultiplier = 0.1f;

	/** Show 3D axis guide lines and transform status HUD in the viewport during modal transforms. */
	UPROPERTY(EditAnywhere, Config, Category = "Transform")
	bool bShowTransformHUD = true;
};
