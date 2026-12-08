// scroll-proportional-resize: mouse resizing in the scrolling layout moves the line between two windows.
//
// 1. A drag on a window border resizes along that border's axis only: the edge comes from the
//    hover icon Hyprland already computed (CInputManager::m_borderIconDirection), so hover icon and
//    drag always agree. Without this, Hyprland starts every border drag as a corner drag (picked by
//    the quadrant of the click) and the scrolling layout applies the horizontal mouse movement to
//    the column width even on a top/bottom border.
// 2. Column widths are traded with the neighbouring column on the dragged side, so the line moves
//    and the columns around it stay put (heights within a column are already traded by Hyprland).
//    Only between two columns fully on screen; at the screen edges the width does not change, and
//    border presses on windows not fully on screen are ignored.
// 3. Border cursors are the symmetric double arrows (ns/ew/nwse/nesw-resize), since the line is
//    resized, not one window.

#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/layout/LayoutManager.hpp>
#include <hyprland/src/layout/target/Target.hpp>
#include <hyprland/src/layout/algorithm/tiled/scrolling/ScrollingAlgorithm.hpp>
#include <hyprland/src/layout/algorithm/tiled/scrolling/ScrollTapeController.hpp>
#include <hyprland/src/layout/supplementary/DragController.hpp>
#include <hyprland/src/pointer/cursor/CursorShapeOverrideController.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>

#include <algorithm>
#include <optional>
#include <string_view>

using namespace Layout;
using namespace Layout::Tiled;
using namespace Layout::Supplementary;

inline HANDLE PHANDLE = nullptr;

// CInputManager::m_borderIconDirection is private; explicit instantiation may name it.
struct SBorderIconTag {
    using type = eBorderIconDirection CInputManager::*;
    friend type memberPtr(SBorderIconTag);
};
template <typename Tag, typename Tag::type M>
struct SExpose {
    friend typename Tag::type memberPtr(Tag) {
        return M;
    }
};
template struct SExpose<SBorderIconTag, &CInputManager::m_borderIconDirection>;

static eBorderIconDirection& borderIcon(CInputManager* im) {
    return im->*memberPtr(SBorderIconTag{});
}

static CFunctionHook* g_dragBeginHook    = nullptr;
static CFunctionHook* g_borderIconHook   = nullptr;
static CFunctionHook* g_resizeTargetHook = nullptr;

constexpr float       MIN_COLUMN_WIDTH = 0.05F; // as in ScrollingAlgorithm.cpp
constexpr float       MAX_COLUMN_WIDTH = 1.F;

static std::optional<eRectCorner> edgeForIcon(eBorderIconDirection d) {
    switch (d) {
        case BORDERICON_UP: return CORNER_TOP;
        case BORDERICON_DOWN: return CORNER_BOTTOM;
        case BORDERICON_LEFT: return CORNER_LEFT;
        case BORDERICON_RIGHT: return CORNER_RIGHT;
        case BORDERICON_UP_LEFT: return CORNER_TOPLEFT;
        case BORDERICON_UP_RIGHT: return CORNER_TOPRIGHT;
        case BORDERICON_DOWN_LEFT: return CORNER_BOTTOMLEFT;
        case BORDERICON_DOWN_RIGHT: return CORNER_BOTTOMRIGHT;
        default: return std::nullopt;
    }
}

static const char* symmetricCursor(eRectCorner e) {
    const bool v = edgeTop(e) || edgeBottom(e), h = edgeLeft(e) || edgeRight(e);
    if (v && h)
        return (edgeTop(e) == edgeLeft(e)) ? "nwse-resize" : "nesw-resize";
    return v ? "ns-resize" : "ew-resize";
}

// --- 1 + 3: border drags start on the hovered edge ----------------------------------------------
using dragBeginFn = void (*)(CDragStateController*, SP<ITarget>, eMouseBindMode, std::optional<eRectCorner>, bool);

static void hkDragBegin(CDragStateController* self, SP<ITarget> target, eMouseBindMode mode, std::optional<eRectCorner> forcedEdge, bool exclusiveDeviceGrab) {
    if (mode == MBIND_RESIZE && !forcedEdge) {
        forcedEdge = edgeForIcon(borderIcon(g_pInputManager.get())); // nullopt off the border (Mod + right drag)

        // the grab area of a column just out of view reaches onto the screen edge; resizing it would
        // pull it into view, so a border press on a tiled window not fully on screen does nothing
        const auto WINDOW = target ? target->window() : nullptr;
        const auto MON    = WINDOW ? WINDOW->m_monitor.lock() : nullptr;
        if (forcedEdge && MON && !target->floating()) {
            const CBox BOX = target->position(), MONBOX = MON->logicalBox();
            if (BOX.x < MONBOX.x - 0.5 || BOX.y < MONBOX.y - 0.5 || BOX.x + BOX.w > MONBOX.x + MONBOX.w + 0.5 || BOX.y + BOX.h > MONBOX.y + MONBOX.h + 0.5)
                return;
        }
    }

    ((dragBeginFn)g_dragBeginHook->m_original)(self, target, mode, forcedEdge, exclusiveDeviceGrab);

    if (forcedEdge && self->target())
        Pointer::Cursor::overrideController->setOverride(symmetricCursor(*forcedEdge), Pointer::Cursor::CURSOR_OVERRIDE_SPECIAL_ACTION);
}

using borderIconFn = void (*)(CInputManager*, PHLWINDOW);

static void hkSetCursorIconOnBorder(CInputManager* self, PHLWINDOW w) {
    const auto before = borderIcon(self);
    ((borderIconFn)g_borderIconHook->m_original)(self, w);
    const auto after = borderIcon(self);
    if (after != before)
        if (const auto edge = edgeForIcon(after))
            Pointer::Cursor::overrideController->setOverride(symmetricCursor(*edge), Pointer::Cursor::CURSOR_OVERRIDE_WINDOW_EDGE);
}

// --- 2: column widths are traded with the neighbour on the dragged side ---------------------------
using resizeTargetFn = void (*)(CScrollingAlgorithm*, const Vector2D&, SP<ITarget>, eRectCorner);

static void hkResizeTarget(CScrollingAlgorithm* self, const Vector2D& delta, SP<ITarget> target, eRectCorner corner) {
    const auto ORIGINAL = (resizeTargetFn)g_resizeTargetHook->m_original;

    const auto DATA   = self->dataFor(target);
    const auto COLUMN = DATA ? DATA->column.lock() : nullptr;
    const auto SD     = COLUMN ? COLUMN->scrollingData.lock() : nullptr;
    if (!SD || !SD->controller || !SD->controller->isPrimaryHorizontal()) {
        ORIGINAL(self, delta, target, corner);
        return;
    }

    // keyboard resizes (no corner) behave like the right edge, as in Hyprland
    const bool LEFT = edgeLeft(corner) && !edgeRight(corner);
    const bool HORIZONTAL = corner == CORNER_NONE || edgeLeft(corner) || edgeRight(corner);

    // the pair of columns on both sides of the dragged line, and how much the left one grows
    auto  left  = LEFT ? SD->prev(COLUMN) : COLUMN;
    auto  right = LEFT ? COLUMN : SD->next(COLUMN);
    float grow  = HORIZONTAL ? (float)(delta.x / self->usableArea().w) : 0.F;

    // only a line between two columns that are both fully on screen: trading with a column out of
    // view would pull it in and shift the view
    if (left && right && grow != 0.F && SD->visible(left, true) && SD->visible(right, true)) {
        const float wl = left->getColumnWidth(), wr = right->getColumnWidth();
        grow           = std::clamp(grow, std::max(MIN_COLUMN_WIDTH - wl, wr - MAX_COLUMN_WIDTH), std::min(MAX_COLUMN_WIDTH - wl, wr - MIN_COLUMN_WIDTH));
        left->setColumnWidth(wl + grow);
        right->setColumnWidth(wr - grow);
    }

    // heights within the column: Hyprland's own logic, without any horizontal movement. It may still
    // touch the width (it clamps the column to the screen), so the width is put back afterwards.
    const float  WIDTH  = COLUMN->getColumnWidth();
    const double OFFSET = SD->controller->getOffset();

    ORIGINAL(self, Vector2D(0.0, delta.y), target, corner);

    if (COLUMN->getColumnWidth() != WIDTH || SD->controller->getOffset() != OFFSET) {
        COLUMN->setColumnWidth(WIDTH);
        SD->controller->setOffset(OFFSET);
        SD->recalculate(true);
    }
}

// --- plugin ---------------------------------------------------------------------------------------
static void* findFunction(const std::string& name, std::string_view demangled) {
    for (const auto& fn : HyprlandAPI::findFunctionsByName(PHANDLE, name))
        if (fn.demangled.find(demangled) != std::string::npos)
            return fn.address;
    throw std::runtime_error(std::format("[scroll-proportional-resize] function {} not found", demangled));
}

APICALL EXPORT std::string PLUGIN_API_VERSION() {
    return HYPRLAND_API_VERSION;
}

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    PHANDLE = handle;

    if (std::string{__hyprland_api_get_hash()} != __hyprland_api_get_client_hash()) {
        HyprlandAPI::addNotification(PHANDLE, "[scroll-proportional-resize] Version mismatch (headers ver is not equal to running hyprland ver)", CHyprColor{1.0, 0.2, 0.2, 1.0}, 5000);
        throw std::runtime_error("[scroll-proportional-resize] version mismatch");
    }

    g_dragBeginHook    = HyprlandAPI::createFunctionHook(PHANDLE, findFunction("dragBegin", "CDragStateController::dragBegin"), (void*)&hkDragBegin);
    g_borderIconHook   = HyprlandAPI::createFunctionHook(PHANDLE, findFunction("setCursorIconOnBorder", "CInputManager::setCursorIconOnBorder"), (void*)&hkSetCursorIconOnBorder);
    g_resizeTargetHook = HyprlandAPI::createFunctionHook(PHANDLE, findFunction("resizeTarget", "CScrollingAlgorithm::resizeTarget"), (void*)&hkResizeTarget);

    if (!g_dragBeginHook->hook() || !g_borderIconHook->hook() || !g_resizeTargetHook->hook())
        throw std::runtime_error("[scroll-proportional-resize] hooking failed");

    return {"scroll-proportional-resize", "Mouse resizing moves the line between windows: one axis per border, widths traded with the neighbouring column", "Garbaz", "0.1"};
}

APICALL EXPORT void PLUGIN_EXIT() {
    ; // hooks are removed by Hyprland
}
