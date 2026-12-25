# Spec: Design system (draft v0.1)

Status: **draft**, decisions 054–069 (see `../decisions.md`).
Covers: theme tokens and palettes, typography, sizing, motion, control list, and mockups of
the main screens. Color values are first proposals — expect tuning once real screens exist.

---

## 1. Character

- **Modern IDE-like**, compact, flat, 1px dividers (decision 010).
- **Owl amber** accent on **warm neutral** grays — a deliberate break from the blue-IDE norm.
- **Native title bar** and OS menu bar (macOS uses the global menu bar).
- **Subtle motion** (100–150 ms), never on data (grid scrolling, typing).
- Accessibility target: **basic** — everything keyboard-reachable, visible focus; no formal
  contrast audit, but palettes below aim for readable text contrast anyway.

---

## 2. Theme architecture

```
resources/themes/owl-dark.json   owl-light.json      (built-in, token format v1)
            │
   ThemeManager (C++, QML_SINGLETON "Theme")
     · mode: System | Light | Dark  (System follows Qt.styleHints.colorScheme)
     · accent override (later: user picks accent)
     · exposes grouped tokens: Theme.color.*, Theme.font.*, Theme.size.*, Theme.radius.*, Theme.motion.*
            │
   OwlSql.Style (custom Qt Quick Controls style, based on Basic templates)
   OwlSql.Ui components read only Theme tokens — never literal colors or sizes
```

- Token files are JSON from day one, so user theme files (post-1.0, decision 030) are only a
  matter of loading from a user directory.
- The editor highlighting theme is a separate KSyntaxHighlighting theme JSON (`owl-dark.theme`,
  `owl-light.theme`), selected together with the UI theme unless overridden.
- Switching themes is live (no restart).

---

## 3. Color tokens

### 3.1 Neutrals (warm)

| Token | Dark | Light | Use |
|---|---|---|---|
| `bg.canvas` | `#161514` | `#FAF9F7` | Content: editor, grid, structure lists, Welcome page; content panes in dialogs, read-only text |
| `bg.surface` | `#1C1B19` | `#F2F0EC` | Chrome: menu bar, sidebar, tab bar, toolbars, bottom panel, gutters; dialogs, popups, menus |
| `bg.raised` | `#242320` | `#FFFFFF` | Inputs, cards |
| `bg.sunken` | `#131211` | `#EAE6E1` | Status bar, list headers, chips, disabled inputs |
| `bg.hover` | `#2B2926` | `#E8E4DE` | Row / control hover |
| `bg.selected` | `#3A2E1B` | `#F6E6CC` | Selected row (accent-tinted) |
| `bg.selectedInactive` | `#2E2C29` | `#E0DBD4` | Selection in an unfocused view |
| `bg.card` | `#1C1B19` | `#FFFFFF` | Cards (`Frame`) on content: the Welcome page's session list and editor |
| `border.subtle` | `#2A2825` | `#E8E4DF` | Grid lines, inner dividers |
| `border.default` | `#38352F` | `#D8D3CC` | Pane dividers, input borders |
| `border.strong` | `#4D4943` | `#B9B3AA` | Hovered inputs, emphasis |
| `text.primary` | `#ECE8E2` | `#1E1C19` | Main text |
| `text.secondary` | `#B3ADA4` | `#4E4943` | Labels, secondary info |
| `text.muted` | `#857F76` | `#7A746B` | Placeholders, NULL, hints |
| `text.disabled` | `#5A5650` | `#AEA89F` | Disabled |

### 3.2 Accent (owl amber)

| Token | Dark | Light | Use |
|---|---|---|---|
| `accent.fill` | `#E8A33D` | `#D99128` | Primary button, switch on, progress |
| `accent.fillHover` | `#F0B356` | `#C98320` | |
| `accent.fillPressed` | `#D08F2A` | `#B57318` | |
| `accent.onFill` | `#1C1300` | `#1C1300` | Text/icons on accent fill (dark text in both themes) |
| `accent.line` | `#E8A33D` | `#C7801A` | Active tab underline, focus ring, selection bar |
| `accent.text` | `#F0B356` | `#955C08` | Links, accent-colored text |
| `accent.subtle` | `#3A2E1B` | `#F6E6CC` | Tinted backgrounds (= `bg.selected`) |

### 3.3 Semantic

| Token | Dark | Light |
|---|---|---|
| `danger` (errors, prod, destructive) | `#EF5B5B` | `#C93A3A` |
| `warning` (warnings, unsaved, truncated) | `#E6C34A` | `#9C7A0C` |
| `success` (committed, connected) | `#5BBE83` | `#2E8A57` |
| `info` (notices, hints) | `#6AA7E8` | `#2F6DB5` |
| `*.subtle` variants | 15 % alpha of the above over `bg.surface` | 12 % alpha |

Staged-edit colors in the grid: edited cell `warning.subtle` + left marker; inserted row
`success.subtle`; deleted row `danger.subtle` + strikethrough.

### 3.4 Session tags and safety levels

Session color tags (user-picked) come from a fixed 8-color set tuned for both themes:
`red, orange, amber, green, teal, blue, violet, pink`.

| Level | Default tag | Extra treatment |
|---|---|---|
| dev | green | — |
| staging | blue | — |
| prod | red | 2px `danger` frame around the workspace, red **PROD** badge in status bar, confirmations (decision 015) |

### 3.5 Grid value colors (toggle, decisions 059, 203)

NULL is always `text.muted`, italic. With "Color values by type" on (`grid.colorByType`, default
on), values are colored by their column's type family (`ResultModel.family`; a column without a
declared type — SQLite expressions — uses each value's kind). `grid.colors.dark` /
`grid.colors.light` in `settings.json` replace any of them: `{"text": "#8CCB8F"}`.

| Family | Types | Token | Dark | Light |
|---|---|---|---|---|
| integer | int, bigint, unsigned, year, oid | `grid.integer` | `#7FB6F0` | `#1F5FA8` |
| real | float, double, numeric / decimal | `grid.real` | `#8E9DF5` | `#1E2F86` |
| text | char, varchar, text, enum, set | `grid.text` | `#8CCB8F` | `#2F7A3A` |
| binary | bytea, blob, binary, bit | `grid.binary` | `#C49AF0` | `#6E35A8` |
| datetime | date, time, timestamp(tz), interval | `grid.date` | `#E0898F` | `#8A2E36` |
| spatial | geometry, geography, point, polygon, … (PostGIS, MySQL, PG geometric) | `grid.spatial` | `#3CC2B3` | `#0F7A70` |
| boolean | bool | `grid.boolean` | `#F0A060` | `#B4561A` |
| json | json, jsonb, arrays | `grid.json` | `#E6C34A` | `#8A6A00` |
| uuid | uuid (also MariaDB's) | `grid.uuid` | `#C9B98F` | `#6B5D3F` |
| network | inet, cidr, macaddr, inet4 / inet6 | `grid.network` | `#6FC8E8` | `#0E6E8C` |
| other | anything else (money, xml, ranges, custom types) | `text.primary` | | |

### 3.6 Object icon colors (decision 201)

Icons of catalog objects (tree, workspace tabs) are tinted by kind; system objects use
`text.muted`. The token is chosen from the icon name (`Theme.objectColorKey(icon)`).

| Token | Objects | Dark | Light |
|---|---|---|---|
| `object.database` | databases | `#E8A33D` | `#B5730F` |
| `object.schema` | schemas | `#A08CF0` | `#6B4FC9` |
| `object.table` | tables | `#6AA7E8` | `#2F6DB5` |
| `object.view` | views, materialized views | `#3CC2B3` | `#13897E` |
| `object.routine` | functions, procedures | `#EC7AB0` | `#C2407F` |
| `object.sequence` | sequences | `#F08A4B` | `#D9692B` |
| `object.type` | types | `#C9A27A` | `#7A5530` |
| `object.extension` | extensions | `#5BBE83` | `#2E8A57` |
| `object.event` | events | `#E6C34A` | `#9C7A0C` |
| `object.role` | roles and users | `#EE8592` | `#B83B4B` |
| `object.column` | columns | `#B3ADA4` | `#4E4943` |
| `object.key` | primary keys | `#E6C34A` | `#9C7A0C` |
| `object.index` | indexes | `#5BBE83` | `#2E8A57` |
| `object.trigger` | triggers | `#F08A4B` | `#D9692B` |
| `object.constraint` | foreign keys, uniques, checks | `#D7A2E8` | `#7D3E98` |
| `object.query` | query tabs | `#8CCB8F` | `#2F7A3A` |

---

## 4. Typography

| Token | Font | Size / line | Use |
|---|---|---|---|
| `font.ui` | Inter | 13 / 18 | Default UI text |
| `font.uiSmall` | Inter | 12 / 16 | Secondary, badges, status bar |
| `font.uiTiny` | Inter | 11 / 14 | Captions, key chips |
| `font.title` | Inter SemiBold | 15 / 20 | Pane and dialog titles |
| `font.heading` | Inter SemiBold | 20 / 26 | Welcome tab, empty states |
| `font.code` | JetBrains Mono | 13 / 20 | SQL editor, DDL views |
| `font.grid` | JetBrains Mono | 12 / 16 | Grid cells (tabular figures, aligned numbers) |

Numbers in the UI use Inter's tabular figures (`font.features: { "tnum": 1 }`).

---

## 5. Size, spacing, radius, elevation, motion

**Zoom** (`Theme.zoom`, 50–200 %, setting `ui.zoom`; View → Zoom In `Ctrl+=` / Zoom Out `Ctrl+-` /
Default Zoom `Ctrl+0`, decision 202): font pixel sizes, sizes, spacing and radii below are the
100 % values and are scaled together; motion is not.

**Spacing scale** (`Theme.space.*`): 2, 4, 6, 8, 12, 16, 24, 32.

| Size token | Value |
|---|---|
| `size.row` (tree, grid, list) | 24 |
| `size.control` (button, input, combo) | 28 |
| `size.controlSmall` | 22 |
| `size.tabBar` | 34 |
| `size.toolbar` | 36 |
| `size.statusBar` | 24 |
| `size.icon` | 16 (14 in dense spots) |
| `size.treeIndent` | 16 |
| `size.splitterHit` | 10 (1px visible line; 3px `accent.line` while hovered or dragged) |

**Radius**: `radius.control` 4, `radius.popup` 8, `radius.pill` 999.

**Elevation**: popups/menus/dialogs = `bg.surface` (the window's chrome) + `border.default` + soft shadow; what they show as content — a page of settings, a list, an editor, an SQL preview, the palette's results — sits on `bg.canvas`, as in the window (decision 225)
(dark: black 40 %, 16px blur; light: black 12 %, 12px blur). Panes have no shadow.

**Motion**: `motion.fast` 100 ms, `motion.normal` 150 ms, easing `OutCubic`.
Used for popup fade/scale, tree expand, panel collapse, toast in/out. Disabled when the OS
requests reduced motion (where Qt exposes it) or by a setting.

**Focus**: 2px `accent.line` ring, radius-matched, offset 1px. Only for keyboard focus.

---

## 6. Iconography

- **Tabler Icons** outline set, 16px, 1.5px stroke, tinted from `text.secondary` (normal),
  `text.primary` (hover/active), `accent.text` (active toggles).
- `OwlIcon { name: "table" }` component → loads the SVG from resources, tints via `color`.
- Engine logos (PostgreSQL, MySQL, MariaDB, SQLite) are separate full-color SVGs used only in the
  session list and connection form.
- Object-kind → icon mapping lives in the catalog (`ObjectNode.icon`), not in QML. A group
  ("Tables") uses the children's plural Tabler icon when one exists, else `stacked-<icon>`: the
  provider draws the child icon twice, offset, the front copy's box cleared behind it.
- Sessions show `server` in their tag color (§3.4). Object icons are colored per §3.6.
- `ToolButton { icon.color }` tints the icon while enabled: Run / Run All `success`, Stop
  `danger`.

---

## 7. Control inventory (`OwlSql.Style` + `OwlSql.Ui`)

**Style (Qt Quick Controls templates):**
Button (primary / secondary / ghost / danger; normal + small; icon-only) · ToolButton ·
SplitButton (`Run ▾`) · TextField · SearchField (icon, clear, shortcut hint) · PasswordField
(reveal toggle) · TextArea · SpinBox · ComboBox (+ searchable variant) · CheckBox · Switch ·
RadioButton · Menu / MenuItem / MenuSeparator · ToolTip (with key chip) · ScrollBar (thin overlay,
widens on hover) · SplitView handle · ProgressBar + BusyIndicator · Dialog · Popup.

**App components:**
WorkspaceTabBar (underline tabs, dirty dot, close on hover, middle-click close, overflow menu,
session color dot) · InnerTabBar (smaller underline tabs inside an object tab) ·
ObjectTree (tree row: chevron, icon, name, badge, muted counts; filter field on top) ·
DataGrid (header: name, type hint, sort arrow, filter button; row-number column; staged-edit
markers; per-type cell editors) · FilterBar (WHERE box + chips for column filters) ·
SqlEditor (gutter: line numbers, error marks, run marker) · ResultTabs · BottomPanel (Log /
History / Messages) · StatusBar items · Badge (DEV/STAGE/PROD, counts) · KeyChip (`Ctrl` `K`) ·
ColorTag dot · Banner (inline error/warning in a pane) · Toast · EmptyState (icon, title, text,
action) · FormRow (label, control, hint, error) · SegmentedControl (`Code | Constructor`) ·
CommandPalette.

Every component appears in a dev-only **Component Gallery** window (`owlsql --gallery`) with a
theme switch (one global `Theme`, so themes are shown one at a time; the UI smoke test
screenshots both). Button variants: `variant: "primary" | "secondary" | "ghost" | "danger"`,
`small: true`, icons via `icon.name: "<tabler-name>"`.

---

## 8. Screen mockups

### 8.1 Main shell (native title bar, prod session active)

```
┌ OwlSql — prod-pg / app_db ───────────────────────────────────── _ □ ✕ ┐
│ File  Edit  View  Session  Query  Tools  Help                         │
├────────────────┬──────────────────────────────────────────────────────┤
│ 🔍 Filter  ⌘K  │ ● Welcome │ ● users │ ● query 1 • │ ● orders │   +    │
│                │━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━│
│ ▾ ● prod-pg    ┃ Data  Structure  Indexes  Foreign keys  DDL  Stats   ┃
│   ▾ app_db     ┃ ───────                                               ┃
│     ▾ public   ┃ WHERE [ status = 'active'                ] (email ▾ ✕)┃
│       ▾ Tables ┃ ┌───┬──────┬──────────────────┬────────────┬────────┐ ┃
│         users  ┃ │ # │ id   │ email            │ created_at │ meta   │ ┃
│         orders ┃ │ 1 │    1 │ ann@example.com  │ 2026-01-02 │ {…}    │ ┃
│       ▸ Views  ┃ │ 2 │    2 │ bob@example.com ▌│ 2026-01-03 │ NULL   │ ┃
│       ▸ Funcs  ┃ └───┴──────┴──────────────────┴────────────┴────────┘ ┃
│   ▸ postgres   ┃ 1 change staged  [Apply] [Discard] [Preview SQL]      ┃
│ ▸ ● local-lite ┃                                                        ┃
├────────────────┴──────────────────────────────────────────────────────┤
│ PROD  prod-pg · PG 17.2 │ Auto-commit │ 1–1000 of ~52k · 38 ms │ Sel 1 │
└───────────────────────────────────────────────────────────────────────┘
   ┃ = 2px red prod frame around the workspace      bottom panel collapsed (Ctrl+J)
```

### 8.2 Welcome tab (session manager)

```
┌ ● Welcome ─────────────────────────────────────────────────────────────┐
│  🦉 OwlSql                                                             │
│ ┌────────────────────────────┐ ┌────────────────────────────────────┐ │
│ │ 🔍 Search sessions…        │ │ prod-pg                      PROD  │ │
│ │ ▾ Work                     │ │ Driver  [🐘 PostgreSQL        ▾]   │ │
│ │   ● prod-pg         PROD   │ │ Name    [prod-pg              ]    │ │
│ │   ● stage-pg        STAGE  │ │ Folder  [Work                 ▾]   │ │
│ │ ▸ Personal                 │ │ Level   ( dev | staging | ●prod )  │ │
│ │ Recent                     │ │ Color  ● ● ● ● ● ● ● ●            │ │
│ │   ● local-lite  2 h ago    │ │ ─ Connection  SSL  SSH  Advanced ─ │ │
│ │                            │ │ Host [db.internal   ] Port [5432]  │ │
│ │                            │ │ User [app           ] Pass [•••• ] │ │
│ │                            │ │ Database [app_db    ]              │ │
│ │ [+ New] [⇪ Import ▾]       │ │ [Paste URL]  [Test] [Save] [Open ▶]│ │
│ └────────────────────────────┘ └────────────────────────────────────┘ │
└────────────────────────────────────────────────────────────────────────┘
```

> **Implemented (M1.9b)** as `WelcomePage.qml` (`SessionList`, `SessionEditor`, `ConnectionField`,
> `SessionRow`, `SafetyBadge`, `TagDot`, `TagSwatch`) over the `Sessions` QML singleton
> (decisions 171–174). The editor has Connection / TLS / SSH / Advanced tabs (SSH: ssh-tunnels.md §5);
> "Recent" is not a separate section yet — the list is ordered by folder.

### 8.3 Query tab

```
┌ ● query 1 • ─────────────────────────────────────────────────────────┐
│ [▶ Run ▾] [■ Stop] │ app_db ▾ │ public ▾ │ ⟲ History │ ☆ Snippets  │
├──────────────────────────────────────────────────────────────────────┤
│  1 │ SELECT u.id, u.email, count(o.id) AS orders                    │
│  2 │ FROM users u                                                    │
│▶ 3 │ JOIN orders o ON o.user_id = u.id                               │
│  4 │ GROUP BY 1, 2                                                   │
│  5 │ ORDER BY orders DESC;                                           │
├══════════════════════════════════════════════════════════════════════┤
│ Result 1 (1000+) │ Result 2 │ Messages                               │
│ ┌──────┬───────────────────┬────────┐                                │
│ │ id   │ email             │ orders │                                │
│ │   12 │ zoe@example.com   │    214 │                                │
│ └──────┴───────────────────┴────────┘                                │
│ Paused at 1000 rows  [Load 1000 more] [Fetch all]          120 ms    │
└──────────────────────────────────────────────────────────────────────┘
```

### 8.4 Table structure editor (decision 212)

Its own workspace tab ("users · Structure", `list-details` icon), not an inner tab of the data
tab; one per table. Opened by the data tab's **Structure** button, **Edit Structure…** (tables) /
**Show Structure** (views) in the tree's menu, F4, and **New Table…** on a Tables group.

```
┌ users │ users · Structure ● ─────────────────────────────────────────┐
│ public.users  table   App users                            ⟳  ▦      │
│ Columns 7 │ Indexes & keys 4 │ Foreign keys 1 │ Checks │ Triggers │ DDL │
│ ┌─────────────────────────────────────────────────────┬────────────┐ │
│ │ ⠿ │ PK │ Name       │ Type        │ Null │ Default  │ Column ·   │ │
│ │ ▌ │ PK │ id         │ bigint      │      │ identity │ status     │ │
│ │ ▌ │    │ email (was mail)          │      │          │ Type […]   │ │
│ │ ▌ │    │ meta  (new)│ jsonb       │  ✓   │ '{}'     │ Default …  │ │
│ └─────────────────────────────────────────────────────┴────────────┘ │
├──────────────────────────────────────────────────────────────────────┤
│ 4 staged changes · 1 destructive   [Discard] [Open in Query Tab] [Apply] │
│  ALTER TABLE public.users RENAME COLUMN mail TO email; …             │
└──────────────────────────────────────────────────────────────────────┘
```

Staged rows use the grid's colors (amber edited, green new, red struck-through removed). The
preview is read-only; hand edits go through Open in Query Tab. DDL is a read-only section with
Copy and Open in Query Tab. Views show Columns and DDL only.

### 8.5 JSON cell editor (decision 022)

```
┌ meta · users #2 ───────────────────── ( Code | ●Constructor ) ─ ✕ ┐
│ ▾ {} object (3)                                        [+ key ▾]  │
│     theme      "string"   │ dark                       │ [type ▾] │
│     beta       boolean    │ ☑                          │          │
│   ▾ tags       [] array (2)                            [+ item]  │
│       0        "string"   │ admin                      │          │
│       1        "string"   │ ops                        │          │
├───────────────────────────────────────────────────────────────────┤
│ ✓ valid JSON · 3 keys                       [Cancel]  [Apply]     │
└───────────────────────────────────────────────────────────────────┘
   Code mode: SqlEditor in JSON highlighting, Format / Minify buttons, live validation.
```

### 8.6 Command palette (Ctrl+K)

```
            ┌──────────────────────────────────────────────┐
            │ 🔍 ord                                       │
            ├──────────────────────────────────────────────┤
            │ ▤ orders          table · prod-pg/app_db     │
            │ ▤ order_items     table · prod-pg/app_db     │
            │ ⚡ Open order report.sql      snippet         │
            │ ⟲ SELECT … FROM orders …     history · 2h    │
            │ ⌘ Toggle order of …          action     Alt+O│
            └──────────────────────────────────────────────┘
   Prefixes: > actions   @ objects   # history   ! snippets
```

> **Implemented (decisions 220, 221):** Ctrl+K or Ctrl+Shift+P. Actions: fuzzy matching on the
> title (and the category), commands that can't run now hidden, `>` lists every action. Objects
> (`@`): tables and views of every connected session, Enter opens the data, Shift+Enter the
> structure. History (`#`): full-text search of the statements run, Enter opens one in a new query
> tab. Plain text searches actions, objects and snippets, the better-matching section first. With
> nothing typed: the recent picks (actions and objects), then the last five statements. Snippets
> (`!`, decision 224): the current query tab's engine and any-engine ones, by name or SQL; Enter
> inserts at the cursor.

### 8.7 Import connections (decision 226)

Two steps in one dialog: where the connections come from, then which of them to import.

```
┌ Import Connections ──────────────────────────────────────────┐
│ Where are your connections?                                  │
│                                                              │
│  FOUND ON THIS COMPUTER                                      │
│  ▣ MySQL Workbench   46 connections · ~/.mysql/workbench/…  ›│
│  ▣ DBeaver            3 connections · ~/.local/share/DBe…   ›│
│  ▣ .pgpass            1 connection  · ~/.pgpass             ›│
│                                                              │
│  FROM A FILE                                                 │
│  ▢ HeidiSQL      File → Export settings, then choose it…    ›│
│  ▢ pgAdmin 4     Tools → Import/Export Servers → servers.json›│
│  ▢ OwlSql        A file from Export Sessions                ›│
│  ▢ .my.cnf       MySQL option file                          ›│
│                                                              │
│  Or drop a file here — OwlSql recognizes the format.         │
│                                                  [Cancel]    │
└──────────────────────────────────────────────────────────────┘

┌ Import from DBeaver ─────────────────────────────── ‹ Back ──┐
│ [☑ All]  Filter…                                             │
│ ☑ prod-db   PostgreSQL  db.internal:5432/app  ⚠ exists ▾ Replace │
│ ☑ shop      MySQL       127.0.0.1:3306/shop   new                │
│ ☐ legacy    PostgreSQL  old.host/legacy via jump  ⚠ .ppk key  │
│                                                              │
│ Put them in folder: [ DBeaver            ▾ ]  (or none)      │
│ Passwords: 2 go to the keychain · 1 will be asked            │
│                                    [Cancel]  [Import 2]      │
└──────────────────────────────────────────────────────────────┘
```

**Step 1 — source.** Every importer is a row (`ConnectionImporter`: name, file hint, default
files). Found ones come first, with how many connections they hold — the found files are read
when the dialog opens (small local files; a file that fails to read shows why instead of a
count). Clicking a found row goes to step 2; a row that wasn't found opens the file picker
filtered to that format, its hint saying how to get the file out of the tool. A file dropped
anywhere on the dialog, or chosen, is recognized by its content as today; an unknown file says
which formats OwlSql reads and stays on step 1.

**Step 2 — choose.** Every connection the source holds, one row each: checkbox, name, engine,
host:port/database (socket or file for local ones), and a status:
- *new* — nothing like it here;
- *exists* — matches a session (`existingSessionFor()`: id, or name and connection); its own
  choice **Replace / Keep both / Skip**, Replace by default when the match is by id (a re-import of
  OwlSql's own export), Skip otherwise;
- warnings on the row they concern (a PuTTY key to convert, unsupported option, missing
  certificate or key file), the full text on hover; skipped engines (SQL Server…) are listed greyed out,
  without a checkbox, so the count adds up.

All / none and a filter for long lists (Workbench files hold dozens). **Folder**: the source's
own folders are kept beneath it; the target is "DBeaver" (the source's name, created if missing,
reused if it exists) by default, any existing folder, or none. A line says where passwords go:
how many reach the keychain and how many will be asked on first connect. **Import N** counts the
checked rows; Back returns to step 1 keeping nothing.

**After.** The dialog closes, the Welcome list selects the first imported session (its folders
opened), and a notice above the list says "Imported 12 connection(s) into DBeaver · 2 skipped"
for ten seconds. **Import N** doesn't count checked rows set to Skip.

**Backend.** `inspectImportPath()` returns the rows (`{key, name, driverId, endpoint, folder,
status, existingId, warnings, skipped}`) and per-source password counts instead of totals;
`importCandidates()` adds each found file's count or read error; `applyImport()` takes the checked
keys, a choice per conflicting key and the target folder (id, a new folder's name, or none). The
importers don't change.

---

## 9. Behavior notes

- **Bottom panel**: collapsed by default; opens itself on an error or server notice; Ctrl+J
  toggles; tabs Log / History / Messages.
- **Status bar** (left → right): session + server version + safety badge · transaction state
  of the current query tab (Auto-commit / Manual commit toggle while idle; "Transaction open · N
  statement(s)" in amber with Commit / Rollback, red when failed or idle over 5 minutes on prod;
  decision 211) · active tab metrics (rows, time,
  fetch progress) · cursor (Ln/Col) or grid selection (count, sum, avg for numbers).
- **Object tabs**: one workspace tab per object for its data; its structure opens in a
  separate Structure tab (§8.4, decision 212).
- **Grid lines**: zebra rows + vertical lines by default; both toggleable in settings.
- **Session color dot** appears on tree root, every tab belonging to the session, and status bar.

---

## 10. Open questions

- ✅ Logo: "J · Folded Wings", an owl that is a database cylinder, with a hand-tuned 16–24 px drawing and an ink-tile app icon (decision 175, `resources/logo/`, `tools/make-app-icons.sh`).
- ✅ OS color scheme: `QStyleHints::colorScheme` / `colorSchemeChanged`; explicit Light/Dark is
  passed back with `setColorScheme()` so native title bars match (decision 107).
- ✅ Reduced motion: Qt 6.12 exposes no OS hint, so it is an OwlSql setting
  (`Theme.reduceMotion`, zeroes `Theme.motion.*`) (decision 108).
- Comfortable density preset (post-1.0) — tokens already allow it.
