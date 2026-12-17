# CustomUI: customising windows

CustomUI reads these files from the client's `CustomUI\` folder. It checks them once per second, so a saved change
shows in game at once.

- `theme.rcss`: RCSS (CSS) loaded after the built-in theme. Any rule wins over the built-in one. Each window's body has
  the classes `cui-window`, `cui-<key>` and `theme-<dark|light|classic>`.
- `<key>.rml`: replaces the body of one window. Write markup only (no `<rml>`, `<head>` or `<body>`); the theme is
  already linked. If the file can't be read, the built-in window is used and `RoPluginHost.log` says why.
- `layout.ini`: window positions, `<key> <x> <y>` per line, written when you drag a window. Delete a line to put that
  window back in its default position.

Drag anywhere on a title bar to move a window. The close and collapse buttons do not start drags. On first open,
windows try to avoid covering other panels, the chat and the shortcut bar. Saved locations take priority.
Use `<handle class="cui-title" move_target="#document">` for the whole title bar in a custom layout.

The Basic Info buttons open `map` (world map), `guild`, `quests`, `friends` and `escoption` (Options menu).
`options` is the settings panel. The minimap HUD and local map use `minimapzoom` and `minimap`; quest details
use `questdetail` and `questrecommendation`. `menu` replaces the collapsible launcher and `shortcuts` and
`quickslots` are the two hotkey bars. Their positions belong to the character, not `layout.ini`. `additional`
covers every other window (chat, item descriptions, NPC dialogs, shops, storage, login, crafting, notices…); its keys
are listed in `AdditionalWindows.inc` and can also be named one by one. Add these keys to **Replaced windows** if
you use a custom list.

Text from the game keeps its colours, made readable on the current theme, and its links: a web link opens in the
browser, an item link shows the item's description, a place link starts navigation.

## basicinfo (Basic Info)

| Name | Type | Value |
| --- | --- | --- |
| `name` | text | character name |
| `job` | text | job name |
| `baseLevel`, `jobLevel` | number | levels |
| `hp`, `maxHp`, `sp`, `maxSp`, `ap`, `maxAp` | number | current / maximum |
| `hpRatio`, `spRatio`, `apRatio`, `baseRatio`, `jobRatio` | number | fill, 0 to 100 |
| `hpLow`, `spLow` | bool | below 25 % |
| `hasAp` | bool | a 4th job (has AP) |
| `basePercent`, `jobPercent` | text | `12.3%`, or `MAX` |
| `weight` | text | `current / maximum` |
| `overweight` | bool | at or over the game's overweight limit |
| `zeny` | text | zeny with thousands separators |
| `expanded` | bool | the window's expanded state |

| Event | Effect |
| --- | --- |
| `toggle` | expands or collapses the window |
| `command(<id>)` | presses one of the game's Basic Info buttons: 192 Status, 193 Options, 194 Items, 195 Equipment, 196 Skills, 199 Friends, 219 Map, 361 Quests, 373 Guild, 214 Chat room, 247 Merchant |

Example `CustomUI\basicinfo.rml`, a minimal HP bar:

```html
<handle move_target="#document"><div class="cui-gauge hp"><div class="cui-gauge-fill"
  data-style-width="hpRatio + '%'"></div><span class="cui-gauge-text">{{hp}} / {{maxHp}}</span></div></handle>
```

## status (Status)

| Name | Type | Value |
| --- | --- | --- |
| `stats` | list | the six stats: `name`, `value`, `bonus`, `cost` (points for the next one), `command` |
| `atk`, `matk`, `def`, `mdef`, `flee` | text | `base + bonus` as the game shows them |
| `hit`, `critical`, `aspd`, `points` | number | hit, critical, attack speed, status points left |
| `guild` | text | guild name |

| Event | Effect |
| --- | --- |
| `command(<id>)` | presses one of the game's Status buttons: a stat's `command` raises it, 201 closes |

## inventory (Inventory)

| Name | Type | Value |
| --- | --- | --- |
| `tab` | number | 0 usable, 1 equipment, 2 etc., 3 favourites (set it to switch tab) |
| `items` | list | the tab's items: `index` (inventory index), `icon` (image source), `amount` |
| `weight`, `zeny` | text | `current / maximum`, zeny |

| Event | Effect |
| --- | --- |
| `use(<index>)` | the game's double click: use, equip, or card composition |
| `press(<index>)` | left button: starts the game's drag (shortcut bar, equipment, ground); right button: item description |
| `hover(<index>)` | tooltip of that item; `hover(0)` hides it |
| `close` | closes the window |

## equipment (Equipment)

| Name | Type | Value |
| --- | --- | --- |
| `costume` | bool | the costume tab is shown (set it to switch) |
| `left`, `right` | list | slots: `slot` (game slot, -1 ammunition), `index` (0 empty), `label`, `name`, `icon` |

| Event | Effect |
| --- | --- |
| `off(<slot>)` | takes the item off |
| `press(<slot>)` | left button: starts the game's drag; right button: item description |
| `hover(<slot>)` | tooltip of that item; `hover(-2)` hides it |
| `close` | closes the window |

Dropping an inventory item on the window equips it.

## skills (Skills)

| Name | Type | Value |
| --- | --- | --- |
| `skills` | list | `id`, `name`, `icon`, `level`, `maxLevel`, `sp`, `upgradable`, `usable` |
| `points` | number | skill points left |

| Event | Effect |
| --- | --- |
| `raise(<id>)` | spends a skill point on the skill |
| `use(<id>)` | uses the skill |
| `press(<id>)` | starts the game's drag (to the shortcut bar) |
| `hover(<id>)` | the skill's description as tooltip; `hover(0)` hides it |
| `close` | closes the window |

## tooltip, roundtooltip (the game's tooltips)

| Name | Type | Value |
| --- | --- | --- |
| `body` | RML | the game's tooltip text, colours as spans (use `data-rml="body"`) |

The tooltip next to the pointer over an item or skill is the `hover` document (body class `cui-hover`), styled with
`.cui-hover`, `.cui-tooltip-title` and `.cui-tooltip-body`.
