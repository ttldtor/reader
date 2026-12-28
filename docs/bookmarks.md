# Named reading bookmarks

Ctrl+D saves a place; Alt+B opens the current book's list. Select with arrows or
Home/End, Enter opens, F2 renames and Delete requests confirmation. The same
commands are available in the menu; see [usage](usage.md#named-reading-bookmarks)
and [Russian usage](usage.ru.md#именованные-закладки-чтения).

![Bookmarks in dark and light themes at 32 columns](images/named-bookmarks-themes.png)

![Adding names, jumping, cancelling/confirming deletion and resizing](images/named-bookmarks-navigation.gif)

These images replay actual Reader terminal cells and colors captured through
Windows ConPTY. The font is approximate; animation timing illustrates the captured
steps and is not a frame-rate or responsiveness measurement.

## Checked scenarios

| Scenario | Result |
| --- | --- |
| Add, list, rename, jump, cancel/confirm deletion, restart | Passed at 32/48 columns in dark/light themes |
| Resize while editing a name | Draft and selected stable ID retained |
| List of 12 marks | Home/End and page navigation reach both ends at 32 columns |
| Local and downloaded OPDS books: rename, same-volume move, restart | Position and ID retained; no extra HTTP requests |
| Unregistered mark, registration, cross-volume move, Find file | Exact place and ID retained |
| Bounded 17.4 MB source | Original byte restored at 32 columns in both themes |
| Comic pages | Named page restored at 32 columns in both themes |
| Markdown reading/source and CSV record/column | Host contracts pass, including viewport reveal and unavailable EOF |
| Invalid/stale state, alias conflicts, atomic failure and concurrent leases | Storage regressions pass without resetting saved marks |

Checks used Windows x64 Release with the published Portals 0.15.0 SDK. They do
not establish physical terminal pixel fidelity or qualification on other systems.
The reusable storage and host checks are described in [developer tools](developers.md#named-bookmark-checks).
