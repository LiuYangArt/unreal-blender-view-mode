# Unreal Blender View Mode

Standalone Unreal Engine 5.8+ / 5.9+ Editor-only plugin bringing Blender-style 3D viewport navigation and modal transforms (`G` / `R` / `S`) into Unreal Engine — designed for Control Rig Animation Mode and general Level / Persona viewports.

## Features (Phase 1)

- **Toolbar Toggle**: One-click `Blender` toggle button (default viewport shortcut **`Alt+W`**, customizable `FInputChord` in Editor Preferences and safely ignored while holding mouse buttons or typing in text fields), `Hide Gizmo` toggle button, and Blender-style `Snap ▾` element popover (`Vertex` / `Edge` / `Edge Center` / `Face` / `Control Rig Control`) on Level Viewport (`LevelEditor.ViewportToolbar`) and Persona Animation Viewport (`AnimationEditor.ViewportToolbar`). When toggled off, 100% native UE controls and transform gizmo are restored.
- **Viewport Navigation** (matches Blender Turntable + Auto Depth + Emulate 3-Button Alt):
  - **Orbit (Turntable)**: `Alt + LMB` or `MMB`
  - **Pan**: `Alt + Shift + LMB` or `Shift + MMB`
  - **Zoom (Dolly)**: `Alt + Ctrl + LMB` (vertical drag, inverted by default) / `Ctrl + MMB` / `Mouse Wheel`
- **Modal Transforms** (Control Rig controls & Level Actors, with full Undo + Sequencer Auto-Key compatibility):
  - **`G` / `R` / `S`**: Free Move / Rotate / Scale without holding mouse buttons
  - **`X` / `V` or `Y` / `Z`**: Lock single axis (1st press Global → 2nd press Local → 3rd press Free; both `V` and `Y` work for Y-axis out of the box, and every hotkey is customizable in **Edit → Editor Preferences → Plugins → Blender View Mode**)
  - **`Alt + LMB` / `MMB` (Auto-Constrain Drag Axis Picker)**: Hold during `G` / `R` / `S` to display 3 dashed Global X/Y/Z preview axes from the pivot and drag toward any axis to highlight & lock it live (release to lock; hold `Shift` for plane exclusion; tap again without dragging to unlock)
  - **`Shift + X / V / Y / Z`**: Lock plane perpendicular to axis
  - **`C`**: Clear active axis constraint
  - **UE Native Grid / Angle / Scale Snapping & `Ctrl` Target Snap**:
    - **`G` (Move)**: Automatically obeys UE's viewport Position Grid toggle & step (incremental quantization); hold **`Ctrl`** to snap the object's Pivot directly onto scene vertices / edges / edge centers / faces / controls (using the `Snap ▾` menu)
    - **`R` (Rotate) / `S` (Scale)**: Obeys UE's viewport Rotation (`10°`, etc.) and Scale (`0.25`, etc.) snap toggles, with **`Ctrl`** acting as a Blender-style temporary invert toggle (hold `Ctrl` to temporarily enable snap when the UE button is off, or temporarily pause snap when the UE button is on)
  - **`B` (Set Snap Base / Temporary Pivot)**:
    - In **`G` (Move)**: Pick a vertex, Control Rig control, or surface point on your selection as the snap base, then automatically snap that exact point to any other scene vertex / surface / control (combinable with `X/V/Z` axis locks; hold `Ctrl` to pause target snapping)
    - In **`R` (Rotate) / `S` (Scale)**: Pick any vertex / control / surface point as a temporary rotation/scaling pivot for the current transform
  - **Direct Numeric Input (Mouse-Direction Aware)**: Type `0-9`, `.`, `-`, `Backspace` while transforming (e.g., `G` → `X` → drag toward desired side → `20` → `Enter` moves 20 cm in your mouse drag direction, or `R` → `Z` → drag → `45` → `Enter`; press `-` to flip direction)
  - **`Shift` (hold)**: 0.1× precision mode
  - **Confirm / Cancel**: `LMB` / `Enter` / `Space` confirms; `RMB` / `Esc` restores exact initial transform and cancels transaction
  - **Viewport HUD**: Live projected 3D axis guide lines and status pill
- **Clear Transforms**:
  - **`Alt + G` / `Alt + R` / `Alt + S`**: Reset Location / Rotation / Scale of selected Control Rig controls (to rest/initial local transform) or selected Actors.

## Installation in Any UE Project

Link live via NTFS Junction (recommended for local development):

```powershell
pwsh Scripts/LinkToProject.ps1 -ProjectDir "C:\Path\To\YourUEProject" -Mode Junction
```

Or copy a standalone snapshot into a VCS-managed project:

```powershell
pwsh Scripts/LinkToProject.ps1 -ProjectDir "C:\Path\To\YourUEProject" -Mode Copy
```

Then enable `"UnrealBlenderViewMode"` (with `"TargetAllowList": ["Editor"]`) in your `.uproject` and build the Editor target.
