# CustomUI: design and milestones

CustomUI (`Plugins/Interface/CustomUI`) replaces the game's interface windows with documents drawn by an HTML/CSS
engine, and lets the player restyle, move, hide and rewrite them. The game keeps running every window's logic: CustomUI
replaces what is drawn and clicked, never the data or the packets. A window not replaced yet still shows the game's own.

## Architecture

```
          WindowProc (keys, chars)       CMouse (g_mouse)
                 |                              |
                 v                              v
      +------------------- Input ----------------------+
      | to RmlUi first; consumed when over a document  |
      | or while a text field of ours has the focus    |
      +-------------------------------------------------+
                 |                              |
  game windows (UIWindowMgr, UI/**)    RmlUi Context ("game")
   still created, run, SendMsg          one ElementDocument per replaced window
   hidden from draw + hit test  <-----  Window classes: read CSession / UI* state
   while replaced                       each frame, call the game's own actions
                                         (SendMsg UM_COMMAND, CloseWindow, packets)
                 |                              |
                 v                              v
      UIWindowMgr::DrawWindows (hooked): game windows, then RmlUi render
                 |
                 v
      Render interface: RmlUi geometry -> RenderCommand (indexed triangle lists, screen
      space, RSF_ALPHA|RSF_NO_DEPTH queue, drawn in submission order) + CTexture
      (TextureCache::CreateTexture + Upload); scissor = CPU clipping of the triangles
```

### UI engine: RmlUi 6.3

`ThirdParty/rmlui` vendors RmlUi 6.3 (tag `6.3`, ba95ffe, MIT, `LICENSE.txt`), core only: `Include/RmlUi/{Core,Config}`
and `Source/Core` without `FontEngineDefault` (no FreeType). It gives RML (HTML-like markup), RCSS (CSS with
transitions, animations, decorators, gradients, flexbox), data models with two-way binding (`{{value}}`, `data-for`,
`data-if`, `data-event-click`), templates, drag handles (`<handle move_target>`), scrolling, text inputs and selects.
It is compiled into the plugin DLL through `plugin.toml`'s `[vendor]` table with `RMLUI_STATIC_LIB`.

### Fonts

`FontEngine.cpp` implements `Rml::FontEngineInterface` with GDI: one `HFONT` per (family, size, weight, style), glyphs
rasterised with `GetGlyphOutlineW` (GGO_GRAY8) into one atlas texture, text in UTF-8 converted to code points. The game's
text is in the client code page (CP949 for kRO); the window classes convert it to UTF-8 before binding
(`MultiByteToWideChar(CP_ACP)` then UTF-8), and user input back. Font family names come from the theme (`font-family`),
default `Segoe UI`, with the game's Korean font (`Gulim`) as fallback for Hangul.

### Rendering

RenderLayer's callbacks run while the world is drawn, before the interface, so a document drawn there would sit under
every game window. CustomUI instead submits its geometry to the game's own renderer queue at the end of
`UIWindowMgr::DrawWindows`, in the same queue the game uses for its windows (`CRenderer::Submit(…, RSF_ALPHA |
RSF_NO_DEPTH)`, never sorted). That queue is drawn by whichever renderer the game uses: DirectX 9, RendererDX12's
DirectX 12 (which supports indexed commands and copies them for its render thread) and DirectX 7, so the UI looks the
same everywhere and needs no shader.

- `CompileGeometry` keeps RmlUi's vertices (premultiplied colour converted back to straight alpha, as the game blends
  `SRCALPHA/INVSRCALPHA`) and indices in a `RenderVertex` array.
- `RenderGeometry` copies them translated into a per-frame arena (two arenas, alternating, so a command published to
  RendererDX12's render thread keeps valid vertices) and submits one indexed `RenderCommand`.
- Scissor (`EnableScissorRegion`, scroll areas, `overflow: hidden`) clips the triangles on the CPU
  (Sutherland–Hodgman against the rectangle; RmlUi's geometry is quads, so this is cheap). Transforms are applied to the
  vertices on the CPU. Clip masks (rounded `overflow`) fall back to the scissor box.
- Textures (`LoadTexture`, `GenerateTexture`, the font atlas) are `CTexture`s created with
  `TextureCache::CreateTexture(w, h, A8R8G8B8)` and filled with `CTexture::Upload`; UVs are scaled by image/texture size
  (the device may round sizes up). `LoadTexture` reads the game's resources by name through `ResourceMgr` (BMP/TGA in
  the GRF, e.g. item icons `유저인터페이스\item\<name>.bmp`) with magenta made transparent, or a file under the client's
  `CustomUI/` folder.
- A device reset (`g_restoreSurfaces`) or renderer change drops every texture and recompiles.

### Input

- Mouse: `UIWindowMgr::ProcessMouse` is hooked. Before the original runs, CustomUI feeds `g_mouse` (position, button
  states, wheel) to the context. When the pointer is over one of its documents (hover element not the context's root),
  or a drag started on one is in progress, the original runs with the pointer moved off screen and buttons/wheel cleared
  (so no game window or the world reacts, while its housekeeping still runs) and `MOUSE_INPUT_HANDLED` is returned;
  `g_mouse` is then restored except for the consumed buttons and wheel.
- Keyboard: `WindowProc` is hooked. While a text field of a document has the focus, `WM_KEYDOWN`/`WM_CHAR`/IME messages
  go to RmlUi and not to the game; otherwise everything goes to the game as before (hotkeys keep opening windows,
  which then show as their replacement).
- Replaced game windows are hidden from the game's drawing and hit testing: their `geometry.visible` is cleared around
  the original `DrawWindows`/`ProcessMouse` and restored right after, so the game's own logic (and every plugin reading
  the window) sees it unchanged.

### Data binding to game state

Each replaced window is a `CustomWindow` subclass (`Windows/*.cpp`) with:

- `id`: the `WindowId` it replaces; `key`: the name used in settings, layout and file names (`basicinfo`, `status`…);
- `Bind(Rml::DataModelConstructor&)`: its data model (values, lists, event callbacks);
- `Update()`: once per frame, reads `g_session`, the game window (`g_windowMgr.basicInfoWnd`…) or its data owner and
  marks only changed variables dirty (`DirtyVariable`), so layout runs only when something changed;
- events: call the game's own code (`g_windowMgr.CloseWindow(id)`, the game window's `SendMsg(UM_COMMAND, …)`,
  `CGameMode::SendMsg`, `CSession` requests), never a new packet path.

The document is shown while the game window exists and is visible (`g_windowMgr.LookupWindow(id)`), so every way the
game opens or closes a window (hotkeys, NPC scripts, packets, other windows) drives the replacement.

### Customisation

- **Settings** (`plugin.toml`, RO Plugins manager): which windows are replaced (`Windows`, one entry per window key,
  all by default), the theme (`Theme`: Dark, Light, Classic), the UI scale (`Scale`, dp ratio) and the opacity.
- **Layout**: every document is draggable by its title (`<handle>`), its position is saved in
  `CustomUI/layout.ini` (`key x y`), clamped to the screen on resolution changes. Basic Info opens top-left and the
  Menu is docked under it, following it when it moves; dragging the Menu away undocks it, dropping it back near
  Basic Info's bottom edge docks it again (`menudock 1|0` in `layout.ini`). A layout editor
  (Layout window, from CustomUI's menu button) shows every replaceable window's outline at once, with snap guides and a
  reset button, and toggles which windows are replaced live.
- **Styling**: `CustomUI/theme.rcss` in the client folder, when present, is loaded after the built-in theme: any
  colour, size, font, border or animation can be overridden with plain CSS selectors (each window's body has the
  class `cui-<key>`).
- **Markup**: `CustomUI/<key>.rml`, when present, replaces the built-in document of that window: the player can
  rearrange a window completely, keeping the data names (`{{hp}}`, `data-event-click="close"` …) documented in
  `docs/custom-ui-data.md`. A broken file falls back to the built-in one with a line in `RoPluginHost.log`.
- Files are re-read when they change (polled once per second), so styling is edited live.

### Theming

One built-in RCSS sheet (`Theme.cpp`) holds every colour and metric as classes: window frame, title bar, buttons,
gauges, slots, tabs, lists, tooltips, inputs. Themes are a body class (`theme-dark`, `theme-light`, `theme-classic`) so
a user sheet can restyle one theme or all.

## Plugins it overlaps

CustomUI declares `conflicts` with the plugins that draw into or reshape windows it replaces entirely: `ExpBars`
(BasicInfo numbers and bottom bar are part of CustomUI's HUD), `ShortcutWindow`, `InventoryWindow`, `NpcDialogLayout`,
`NpcSelectMenu`, `MenuButtons`, `WindowButtons`, `MessageBoxes`. Plugins that change data or text (`Fonts`,
`TranslateText`, `TextDrawHooks`, `NumberFormats`) keep working on the windows not replaced yet; conflicts are added as
each window lands.

## Window inventory and priority

From `UI/Window/WindowId.h` (295 ids; several are tabs/modes of one window). Order = priority.

| Pri | Group | WindowIds (value) |
| --- | --- | --- |
| 1 | HUD core | BASICINFOWND (0) ✓, SHORTCUTWND (36) ✓, MINIMAPWND (273) ✓, CHATWND (1), MENUICONWND (307) ✓, QUIKSLOTWND (159) ✓ |
| 2 | Character | ITEMWND (8) ✓, EQUIPWND (10) ✓, STATUSWND (11) ✓, SKILLLISTWND (37) ✓, SKILLDESCRIBEWND (46), ITEMCOLLECTIONWND (12), TOOLTIPWND (9) ✓, ROUNDBOXTOOLTIPWND (276) ✓, SWAPEQUIPMENTWND (296), SECONDCOSTUMEWND (259) |
| 3 | NPC & dialogs | SAYDIALOGWND (16), SAYDIALOGWND_OVERLAY (226), CHOOSEWND (17), NPCEDITDIALOGWND (56), NPCTEXTEDITDIALOGWND (100), ITEMDROPCNTWND (15), NOTICECONFIRMWND (20), RESTARTWND (19), QUITWND (48), COMBOBOXWND (26), COMBOBOXIDWND (260), MENUWND (18), IMGMENUWND (122), TRANSMENUWND (291), REPLAYMESSAGEBOXWND (600), DISCONNECTEDSERVERMSGWND (332) |
| 4 | Login flow | LOGINWND (3), LOGINOTPWND (180), SELECTSERVERWND (2), NEWSELECTCHARWND (277), SELCHARFORUSERVERWND (127), NEWMAKECHARWND (278), MAKECHARWND (4), WAITWND (6), LOADINGWND (7), SECONDPASSWORDINPUTWND (199), SECONDPASSWORDEDITWND (200), CHANGENAMEWND (128), WAITDBSAVEWND (10024) |
| 5 | Shops & trade | ITEMSHOPWND (22), ITEMSHOPWND2 (160), ITEMPURCHASEWND (23), ITEMSELLWND (24), ITEMSELLWND2 (161), CHOOSESELLBUYWND (25), EXCHANGEWND (31), EXCHANGEACCEPTWND (32), ITEMSTOREWND (33) + ITEMSTORESUBWND_TAB_0..7, ITEMSTOREFINDWND (153), MERCHANTITEMWND (40), MERCHANTSHOPMAKEWND (41/174), MERCHANTMIRRORITEMWND (42/175/179), MERCHANTITEMSHOPWND (43/177), MERCHANTITEMPURCHASEWND (44/178), MERCHANTITEMMYSHOPWND (45/176), MERCHANTSHOPTITLE (189), MERCHANTITEMPURCHASEMSGWND (230), MERCHANTITEMLOGWND (257/258), PARAITEMSHOPWND (254), PARAITEMPURCHASEWND (255), PARARESULTWND (256), BARTERMARKETWND (334), BARTERITEMPURCHASEWND (335), EXPANDEDBARTERMARKETWND (341), EXPANDEDBARTERITEMPURCHASEWND (342), SEARCH_STORE_INFO (181), CASHSHOP_WND (318), NCASHWND (184), NCASH_CALLWND (190), BANKWND (251), BANK_NEWWND (275), ROSHOPWND (136) |
| 6 | Social | GUILDWND (59) ✓ and GUILD*WND (60–66, 75, 76, 212–215, 253), CLANINFOMANAGEWND (237), MESSENGERWND (69), MESSENGERGROUPWND (34) ✓, WHISPERWND (67), FRIENDOPTIONWND (68), PARTYSETTINGWND (53/207), MINIPARTYWND (301), PARTYINVITATIONTOWND (208), JOINPARTYACCEPTWND (35), JOINGUILDACCEPTWND (70), ALLYGUILDACCEPTWND (72), JOINFRIENDACCEPTWND (109), COUPLEACCEPTWND (104), BABYACCEPTWND (105/110), STARPLACEACCEPTWND (119), MIXACCEPTWND (163), CHATROOMMAKEWND (27), CHATROOMWND (28), CHATROOMCHANGEWND (30), PASSWORDWND (29), SUBCHATHISWND (130/131), SUBCHATMINIWND (133), BATTLEMSGOPTIONWND (132), PROHIBITLISTWND (103), REGISTERPARTYWND (323), ADVENPARTYBOARDWND (324), REQUESTJOINPARTYWND (326), APPLYFORPARTYWND (345), SEEKPARTY* (164, 168, 169, 170, 173) |
| 7 | Companions | PETINFOWND (88), PETEGGLISTWND (90), PETTAMINGDECEIVEWND (91), PETEVOLUTIONWND (261), HOMUNINFOWND (113), MERINFOWND (125), SELECTCARTWND (95) |
| 8 | Notifications & HUD extras | NOTIFYLEVELUPWND (21), NOTIFYJOBLEVELUPWND (49), NOTIFYQUESTWND (143), NOTIFYITEMOBTAINWND (58), ITEMPARAMCHANGEDISPLAYWND (50), NOTICEWND (93), TIPOFTHEDAYWND (38), TIPBOXWND (315), HOTKEYGUIDEWND (303), BALLOONOPENBTN (358), MONSTERDISPLAYWND (201), QUESTDISPLAY (204), ACHTRACINGWND (271), SKILLDELAYINFO (10030), DEBUFFREMOVEWND (10032) |
| 9 | Items & crafting | ITEMIDENTIFYWND (73), ITEMCOMPOSITIONWND (74), COMPOSITIONWND (52), ITEMREPAIRWND (107), WEAPONREFINEWND (111), REFININGWND (295), MAKETARGET* (79–81), MAKINGARROWLISTWND (94), SPELLLISTWND (99), MERGEITEMWND (227), CARDITEMILLUSTWND (47), ILLUSTWND (78), MULTIILLUSTWND_SLOT_0..9 (216–225), COMBINEDCARDITEMCOLLECTIONWND (82), ITEMCOLLECTION_COMPARISONWND (234), COMBINEDCARDITEMCOLLECTION_COMPARISONWND (250), GRADEENCHANTWND (343), CHANGEMATERIALWND (344), ITEMREFORMWND (348), ENCHANTUI (10006), LAPINEBOXWND (290), LAPINEUPGRADEBOXWND (302), SELECTPACKAGEITEMBOX (10033), PREVIEWEQUIPWND (294), EQUIPMENTPROPERTIESWND (10001), EQUIPWND_VIEWOTHER (139), YOURITEMWND (138) |
| 10 | Big panels | RENEWQUESTWND (321/322), RENEWQUESTUI (10008–10010) ✓, LEGACYQUESTWND (134), ACHIEVEMENTWND (270), ROMAPWND (140) ✓, MINIMAPZOOMWND (14) ✓, NAVIGATIONV4WND (203) and NAVIGATION* (229, 306, 314), RODEX* (262–265), MAILLISTWND (117), MAILVIEWWND (118), AUCTIONWND (120/121), ADVENTUREGUIDE (10002), GAMESETTINGSUI (10014) ✓, ESCOPTIONWND (155) ✓, OPTIONWND (13), HOTKEYWND (156) ✓, EXMACRO_SETUPWND (191), MACRO* (285–287, 359, 10005), CAPTCHA* (284, 288), STYLINGSHOPWND (281), COLLECTIONSYSTEMWND (196), REPUTEWND (346), RUNESYSTEMWND (361/362), PROBABILITYTABLE (10012), EXCHANGEUI (10011), CHECKATTENDANCEWND (328), ROULLETTEWND (268/269), MILEAGEWND (267), MEMORIALDUNWND (137), ENTRYQUEUE* (209–211), BATTLEFIELD* (157, 165–167), REBIRTHWND (129), BOOKWND (106), KEYSTROKEWND (85), EMOTIONWND (86), CASHEMOTIONLISTWND (87), COMMANDLISTWND (112), AUTOMESSAGEWND (116), GRAFFISTRBOXWND (101), TALKBOXTRAPINPUTWND (84), STOREPASSWORDINPUTWND (115), SKILLNAMECHANGEWND (55), CANDIDATEWND (51), NOTEWND (333), ACCOUNTLIMITEDTOOLWND (340), MONSTERINFOWND (77), VIDEOWND (304, kept: video surface), replay windows (186, 187, 198), debug windows (183, 158, 289) |

Not replaced on purpose: `EDITCTRLWND` (274, an edit control used inside other windows), `VIDEOWND` (304) and the
unknown/unused ids.

## Milestones

Check each milestone in game through GameControl (`game_screenshot`, `game_windows`, `game_open_window`, actions).

1. **Engine + first window.** Plugin skeleton, RmlUi vendored and compiled, GDI font engine, render interface into the
   game's queue, mouse/keyboard capture, built-in theme, user theme/markup files, layout file. Replaces **BasicInfo**
   (0): name, job, levels, HP/SP gauges, base/job experience, weight, zeny, the window buttons (Status, Items, Equip,
   Skill, Map, Friends, Guild, Quest, Options), drag to move, position saved.
2. **Character windows.** Status (11), Inventory (8, tabs, icons, counts, use/equip by double click, drag to the
   shortcut bar through the game's drag state), Equipment (10), Skill list (37) with level-up, tooltips (9, 276).
3. **HUD.** Shortcut bar (36), minimap (14), local map (273), chat (1: history, tabs, input, whisper), menu icons (307),
   buffs/cast/exp bars as HUD widgets; layout editor.
4. **NPC and dialogs.** Say/choose/input/number dialogs, message boxes, restart/quit, combo boxes, menus.
5. **Login flow.** Login, server select, character select (with the game's character preview), character make,
   loading screen, PIN windows.
6. **Shops, trade, storage, vending, cash shop.**
7. **Party, guild, friends, chat rooms, companions.**
8. **Remaining panels** (quests, achievements, mail, world map, settings…), notifications, crafting.

The list of windows replaced and remaining is kept in this file's table above (a ✓ marks the replaced ones).
