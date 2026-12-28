# Book typography

Reader applies a shared reflow profile to prose in FB2, EPUB, MOBI, HTML/XHTML, supported Office documents and plain text opened in reflow mode. Markdown keeps its own structural spacing. PDF, DjVu, comics and source views retain their separate layout.

Open **Menu → Settings → Book typography**. Up/Down selects a setting and Left/Right changes its current value:

| Setting | Meaning |
| --- | --- |
| Book style: Book / Compact | Enable the book profile or keep source geometry without its defaults |
| First indent | 0–8 cells; reduced automatically in narrow reading columns |
| Paragraph gap | 0–2 blank rows between ordinary prose paragraphs |
| Heading gap | 0–3 blank rows around headings |
| Hyphenation | Off, Auto, Russian or English |
| New-book align | Default for books without a saved reading position |

The initial book default is justified, with its final line left aligned. Existing per-book alignment and an explicit command-line choice keep their priority. F5 changes the current book's alignment. Reading/source widths and one/two-page layout remain independent settings.

The profile fills missing geometry. An authored zero indent or spacing is meaningful and stays zero. Explicit source alignment, verse, captions, literal text, code, list and quotation structure, tables and existing separators retain their own geometry. This is a terminal reflow policy, not a browser CSS or print-page engine.

Auto hyphenation uses declared natural-language metadata or an inherited paragraph language. It currently supports Russian and US English. Unknown or unsupported language metadata leaves hyphenation off; select a language explicitly if a book omits it. This does not use the programming-language detector. Inline code and links conservatively disable discretionary hyphens for their paragraph. Words outside the bounded matcher, URLs and unsupported scripts retain normal wrapping.

Discretionary hyphens are presentation-only. They do not alter book text, search offsets, block identities or saved positions. Typography changes reflow around the same canonical anchor. Preferences are stored separately in `book-style.xml` in the selected state directory; `--no-state` uses session-only choices.

Native hyphenation needs matching Portals headers and libraries. Development can use the explicit SOURCE provider; shipping packages must use a published, verified SDK with this API. No JavaScript, TeX executable or external converter runs while reading.


![Narrow reading column](images/book-typography-narrow.png)

[Scroll and resize checkpoints](images/book-typography-checkpoints.gif). Captured VT cells, approximate font; checkpoint timing is illustrative.
