# CustomUI: customising windows

CustomUI reads these files from the client's `CustomUI\` folder. It checks them once per second, so a saved change
shows in game at once.

- `theme.rcss`: RCSS (CSS) loaded after the built-in theme. Any rule wins over the built-in one. Each window's body has
  the classes `cui-window`, `cui-<key>` and `theme-<dark|light|classic>`.
- `<key>.rml`: replaces the body of one window. Write markup only (no `<rml>`, `<head>` or `<body>`); the theme is
  already linked. If the file can't be read, the built-in window is used and `RoPluginHost.log` says why.
- `layout.ini`: window positions, `<key> <x> <y>` per line, written when you drag a window. Delete a line to put that
  window back in its default position.

Drag a window by an element inside `<handle move_target="#document">`.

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
