# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0

"""Process tests: python cli_tests.py <reader executable> <samples directory>."""
import hashlib
import json
import pathlib
import shutil
import subprocess
import sys
import tempfile
import struct
import zipfile

exe = pathlib.Path(sys.argv[1]).resolve()
samples = pathlib.Path(sys.argv[2]).resolve()

def run(*args):
    return subprocess.run([str(exe), *map(str, args)], capture_output=True, timeout=20)

def check(condition, message):
    if not condition:
        raise AssertionError(message)

def epub(path, content, media="application/xhtml+xml"):
    """Create an original single-spine test book; content bytes keep their encoding."""
    container = '<container xmlns="urn:oasis:names:tc:opendocument:xmlns:container"><rootfiles><rootfile full-path="book.opf"/></rootfiles></container>'
    package = ('<package xmlns="http://www.idpf.org/2007/opf"><metadata><title>Original XML case</title></metadata>'
               '<manifest><item id="text" href="book.xhtml" media-type="' + media + '"/></manifest>'
               '<spine><itemref idref="text"/></spine></package>')
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as archive:
        archive.writestr("mimetype", "application/epub+zip")
        archive.writestr("META-INF/container.xml", container)
        archive.writestr("book.opf", package)
        archive.writestr("book.xhtml", content)

with tempfile.TemporaryDirectory(prefix="reader-cli-") as temporary:
    root = pathlib.Path(temporary)
    state = root / "never-created" / "state"
    help_result = run("--state-dir", state, "missing.fb2", "--help")
    check(help_result.returncode == 0, "help exit")
    help_text = help_result.stdout.decode("utf-8")
    for text in ("Usage:", "--inspect", "--cell-size", "--columns", "--alignment",
                 "--pdf-dpi", "--djvu-subsample", "--no-images", "--state-dir", "--no-state", "--memory-mib", "--cache-mib", "--page-mib",
                 "--comic-wheel-lines", "--syntax", "--code-language", "--list-code-languages", "--encoding", "--text-mode", "Exit codes:"):
        check(text in help_text, f"help missing {text}")
    check(not state.exists(), "help created state")
    catalog = run("--state-dir", state, "--list-code-languages")
    check(catalog.returncode == 0, "language catalogue requires no book")
    names = catalog.stdout.decode("utf-8").splitlines()
    check(len(names) >= 100 and len(names) == len(set(names)), "language catalogue must be broad and unique")
    check(not state.exists(), "catalogue created state")
    for args in ((), ("--unknown",), ("--columns", "9", "book.fb2"),
                 ("--columns", "201", "book.fb2"), ("--columns", "abc", "book.fb2"),
                 ("--cell-size", "0x2", "book.fb2"), ("--cell-size", "1x257", "book.fb2"),
                 ("--cell-size", "1X2", "book.fb2"), ("--alignment", "middle", "book.fb2"),
                 ("--state-dir",), ("--syntax", "wrong", "book.fb2"),
                 ("--code-language", "definitely-not-a-language", "book.fb2"),
                 ("--encoding",), ("--encoding", "unknown", "book.txt"),
                 ("--text-mode",), ("--text-mode", "unknown", "book.txt"),
                 ("--djvu-subsample",), ("--djvu-subsample", "0", "book.djvu"),
                 ("--djvu-subsample", "17", "book.djvu"), ("--djvu-subsample", "wrong", "book.djvu"),
                 ("--pdf-dpi",), ("--pdf-dpi", "35", "book.pdf"),
                 ("--pdf-dpi", "301", "book.pdf"), ("--pdf-dpi", "abc", "book.pdf"),
                 ("--memory-mib",), ("--memory-mib", "63", "book.fb2"),
                 ("--memory-mib", "4097", "book.fb2"), ("--memory-mib", "wrong", "book.fb2"),
                 ("--cache-mib", "15", "book.cbz"),
                 ("--cache-mib", "1025", "book.cbz"), ("--page-mib", "0", "book.cbz"),
                 ("--page-mib", "129", "book.cbz"), ("--comic-wheel-lines",),
                 ("--comic-wheel-lines", "0", "book.cbz"), ("--comic-wheel-lines", "21", "book.cbz"),
                 ("--comic-wheel-lines", "abc", "book.cbz"), ("a.fb2", "b.fb2")):
        result = run(*args)
        check(result.returncode == 2, f"invalid arguments: {args}: {result.returncode}")
    djvu_result = run("--inspect", "--state-dir", state, samples / "format-original.djvu")
    check(djvu_result.returncode == 0 and b"Format: DjVu" in djvu_result.stdout and b"Pages: 3" in djvu_result.stdout
          and b"Contents: 3" in djvu_result.stdout and b"Source subsample: auto" in djvu_result.stdout,
          f"DjVu sample inspection: {djvu_result.stderr!r}")
    check(not state.exists(), "DjVu inspection created reading state")
    renamed_djvu = root / "signature-over-extension.epub"
    shutil.copyfile(samples / "format-original.djvu", renamed_djvu)
    check(b"Format: DjVu" in run("--inspect", "--djvu-subsample", "2", renamed_djvu).stdout,
          "DjVu signature did not override EPUB suffix")
    renamed_pdf = root / "pdf-over-djvu.djvu"
    shutil.copyfile(samples / "format-original.pdf", renamed_pdf)
    check(b"Format: PDF" in run("--inspect", renamed_pdf).stdout, "PDF signature lost to DjVu suffix")
    check(run("--inspect", "--djvu-subsample", "auto", samples / "format-original.djvu").returncode == 0,
          "Explicit automatic DjVu source reduction rejected")
    pdf_result = run("--inspect", "--state-dir", state, samples / "format-original.pdf")
    check(pdf_result.returncode == 0 and b"Format: PDF" in pdf_result.stdout and b"Pages: 3" in pdf_result.stdout
          and b"Contents: 3" in pdf_result.stdout and b"Raster DPI: 144" in pdf_result.stdout,
          f"PDF sample inspection: {pdf_result.stderr!r}")
    check(not state.exists(), "PDF inspection created state")
    disguised = root / "pdf-as-text.txt"
    shutil.copyfile(samples / "format-original.pdf", disguised)
    check(b"Format: PDF" in run("--inspect", "--pdf-dpi", "73", disguised).stdout, "PDF signature must beat suffix")
    misleading = root / "epub-as-pdf.pdf"
    shutil.copyfile(samples / "format-original.epub", misleading)
    check(b"Format: EPUB" in run("--inspect", misleading).stdout, "EPUB signature must beat PDF suffix")
    broken_pdf = root / "broken.pdf"
    broken_pdf.write_bytes(b"%PDF-1.7\ntruncated")
    check(run("--inspect", broken_pdf).returncode == 3, "Malformed PDF typed book error")
    notices = exe.parent / "licenses/pdfium-8179"
    manifest = json.loads((notices / "manifest.json").read_text())
    for name, digest in manifest["notices"].items():
        check(hashlib.sha256((notices / name).read_bytes()).hexdigest() == digest,
              f"PDF notice missing or changed: {name}")
    package = next(p for p in manifest["packages"] if p["platform"] == ("win-x64" if sys.platform == "win32" else "linux-x64"))
    check(hashlib.sha256((exe.parent / package["runtime"]).read_bytes()).hexdigest() == package["runtime_sha256"],
          "Packaged PDF runtime does not match pinned manifest")
    check(not manifest["configuration"]["pdf_enable_v8"] and not manifest["configuration"]["pdf_enable_xfa"],
          "PDF JavaScript/XFA selection changed")
    md_result = run("--inspect", "--state-dir", state, samples / "format-original.md")
    md_text = md_result.stdout.decode("utf-8")
    check(md_result.returncode == 0 and "Format: Markdown" in md_text and "Images: 1" in md_text,
          f"Markdown/image inspection failed: {md_result.stderr!r}")
    check("Code language: Python" in md_text or "Code language: python" in md_text,
          f"Markdown fence language not passed to highlighter: {md_text}")
    check(not state.exists(), "Markdown inspection created reading state")
    for suffix, name in (("html", "HTML"), ("xhtml", "XHTML")):
        markup_result = run("--inspect", "--state-dir", state, samples / ("format-original." + suffix))
        markup_text = markup_result.stdout.decode("utf-8")
        check(markup_result.returncode == 0 and ("Format: " + name) in markup_text and "Images: 1" in markup_text,
              f"Standalone {name} inspection failed: {markup_result.stderr!r}")
        check(not state.exists(), "Standalone markup inspection created state")
    htm = root / "legacy.HTM"
    htm.write_bytes("<p>Привет</p>".encode("cp1251"))
    check(run("--inspect", "--encoding", "windows-1251", htm).returncode == 0, "HTML explicit decoding")
    check(run("--inspect", htm).returncode == 3, "HTML must not guess legacy encoding")
    generator_output = root / "generator-help-must-not-create"
    generated_help = subprocess.run([sys.executable, str(samples.parent / "tools/generate_office_samples.py"),
                                    "--output-dir", str(generator_output), "--help"],
                                   capture_output=True, timeout=20)
    check(generated_help.returncode == 0 and b"--format" in generated_help.stdout,
          "Office sample generator help failed without data")
    check(not generator_output.exists(), "Office sample generator help wrote files")
    docx_result = run("--inspect", "--state-dir", state, samples / "format-original.docx")
    docx_text = docx_result.stdout.decode("utf-8")
    check(docx_result.returncode == 0 and "Format: DOCX" in docx_text and "Images: 1" in docx_text,
          f"DOCX original sample inspection failed: {docx_result.stderr!r}")
    check("Code language: python" in docx_text or "Code language: Python" in docx_text,
          "DOCX title metadata did not reach automatic code highlighting")
    check(not state.exists(), "DOCX inspection created state")
    odt_result = run("--inspect", "--state-dir", state, samples / "format-original.odt")
    odt_text = odt_result.stdout.decode("utf-8")
    check(odt_result.returncode == 0 and "Format: ODT" in odt_text and "Images: 1" in odt_text,
          f"ODT original sample inspection failed: {odt_result.stderr!r}")
    check("Code language: python" in odt_text or "Code language: Python" in odt_text,
          "ODT title metadata did not reach automatic code highlighting")
    check(not state.exists(), "ODT inspection created state")
    rtf_result = run("--inspect", "--state-dir", state, samples / "format-original.rtf")
    rtf_text = rtf_result.stdout.decode("utf-8")
    check(rtf_result.returncode == 0 and "Format: RTF" in rtf_text and "Images: 1" in rtf_text,
          f"RTF original sample inspection failed: {rtf_result.stderr!r}")
    check("Code language: python" in rtf_text or "Code language: Python" in rtf_text,
          "RTF title metadata did not reach automatic code highlighting")
    check(not state.exists(), "RTF inspection created state")
    plain = root / "текст.TXT"
    plain.write_bytes("First line.\r\nSecond line.\r\n\r\nВторой абзац.\r\n".encode("utf-8"))
    for mode, count in (("reflow", 2), ("literal", 4)):
        result = run("--inspect", "--no-state", "--text-mode", mode, plain)
        check(result.returncode == 0, f"plain text {mode}: {result.stderr!r}")
        check(b"Format: TXT" in result.stdout and f"Paragraphs: {count}" in result.stdout.decode("utf-8").splitlines(),
              f"plain paragraph policy {mode}: {result.stdout!r}")
    legacy_text = "Привет, Ёж! № 42 €"
    for name, encoding, bom, flag in (("utf8", "utf-8", b"\xef\xbb\xbf", "auto"),
                                      ("le", "utf-16le", b"\xff\xfe", "auto"),
                                      ("be", "utf-16be", b"\xfe\xff", "auto"),
                                      ("explicit-le", "utf-16le", b"", "utf-16le"),
                                      ("cp1251", "cp1251", b"", "windows-1251")):
        encoded = root / (name + ".text")
        encoded.write_bytes(bom + legacy_text.encode(encoding))
        result = run("--inspect", "--encoding", flag, encoded)
        check(result.returncode == 0 and b"Format: TXT" in result.stdout,
              f"text encoding {flag}: {result.stderr!r}")
    western = root / "cp1252.txt"
    western.write_bytes("café €".encode("cp1252"))
    check(run("--inspect", "--encoding", "windows-1252", western).returncode == 0, "explicit CP1252")
    for payload in (b"\xc0\xaf", b"\xff\xfe\x41", b"binary\x00text", b"\xed\xa0\x80"):
        plain.write_bytes(payload)
        check(run("--inspect", plain).returncode == 3, "malformed plain text accepted")
    plain.write_bytes("Привет".encode("cp1251"))
    check(run("--inspect", plain).returncode == 3, "auto guessed a legacy encoding")
    check(not state.exists(), "text inspect created state")
    for name in ("format-original.fb2", "format-original.fb2.zip", "format-original.epub",
                 "format-кириллица.fb2", "format-original.mobi", "format-palmdoc.mobi",
                 "format-cp1252.mobi", "format-kf8.azw3", "format-native-kf8.azw3"):
        result = run("--inspect", "--state-dir", state, samples / name)
        check(result.returncode == 0, f"inspect {name}: {result.stderr!r}")
        output = result.stdout.decode("utf-8")
        for label in ("Format:", "Blocks:", "Resources:", "Contents:", "Links:"):
            check(label in output, f"inspect {name}: missing {label}")
        check(not state.exists(), "inspect created state")
    for mode in ("auto", "author", "off"):
        result = run("--inspect", "--syntax", mode, samples / "format-code.epub")
        check(result.returncode == 0, f"syntax mode {mode}: {result.stderr!r}")
        check(b"Code regions:" in result.stdout, "syntax inspect statistics")
    syntax_book = samples / "format-syntax.epub"
    implicit = run("--inspect", syntax_book)
    explicit = run("--inspect", "--syntax", "auto", syntax_book)
    disabled = run("--inspect", "--syntax", "off", syntax_book)
    check(implicit.returncode == explicit.returncode == disabled.returncode == 0,
          "default syntax inspection failed")
    check(implicit.stdout == explicit.stdout, "syntax without an option must default to auto")
    check(implicit.stdout != disabled.stdout, "default syntax did not annotate code")
    xhtml = '<html xmlns="http://www.w3.org/1999/xhtml"><head><title>Case</title></head><body><p>Ordinary XML.</p></body></html>'
    xml_cases = {
        "mismatch": '<html><body><p>broken</body></html>',
        "two-roots": xhtml + xhtml,
        "utf8-nul-tail": xhtml + '\x00ignored',
        "utf16-nul-tail": ('<?xml version="1.0" encoding="UTF-16"?>' + xhtml + '\x00ignored').encode("utf-16"),
        "missing-body": '<html xmlns="http://www.w3.org/1999/xhtml"><head/></html>',
        "undeclared-prefix": '<html><body><x:code>text</x:code></body></html>',
        "foreign-root": '<html xmlns="urn:foreign"><body><p>text</p></body></html>',
        "duplicate-attribute": '<html><body><p id="a" id="b">text</p></body></html>',
        "invalid-xml-prefix": '<html xmlns:xml="urn:foreign"><body><p>text</p></body></html>',
        "unknown-entity": xhtml.replace("Ordinary XML.", "&readerUnknown;"),
        "missing-semicolon": xhtml.replace("Ordinary XML.", "&#160"),
        "raw-ampersand": xhtml.replace("Ordinary XML.", "A & B"),
        "zero-scalar": xhtml.replace("Ordinary XML.", "&#0;"),
        "surrogate-scalar": xhtml.replace("Ordinary XML.", "&#xD800;"),
        "outside-unicode": xhtml.replace("Ordinary XML.", "&#x110000;"),
        "custom-dtd-entity": '<!DOCTYPE html [<!ENTITY custom "value">]>' + xhtml.replace("Ordinary XML.", "&custom;"),
        "too-deep": '<html><body>' + '<div>' * 260 + 'text' + '</div>' * 260 + '</body></html>',
    }
    for name, content in xml_cases.items():
        book = root / ("xml-" + name + ".epub")
        epub(book, content)
        result = run("--inspect", "--state-dir", state, book)
        check(result.returncode == 3, f"invalid XHTML accepted or HTML fallback used: {name}: {result.stderr!r}")
        check(not state.exists(), "invalid XHTML inspection created state")
    for name, content in {
        "default-namespace": xhtml,
        "no-namespace-legacy": '<html><body><p>Legacy XML.</p></body></html>',
        "prefixed": '<h:html xmlns:h="http://www.w3.org/1999/xhtml"><h:body><h:p>Prefixed XML.</h:p></h:body></h:html>',
        "utf16": ('<?xml version="1.0" encoding="UTF-16"?>' + xhtml).encode("utf-16"),
    }.items():
        book = root / ("xml-" + name + ".epub")
        epub(book, content)
        result = run("--inspect", "--state-dir", state, book)
        check(result.returncode == 0, f"valid XHTML rejected: {name}: {result.stderr!r}")
        check(not state.exists(), "valid XHTML inspection created state")
    html_book = root / "actual-html.epub"
    epub(html_book, '<html><body><p>Still tolerant<br>HTML &nbsp; content.', media="text/html")
    result = run("--inspect", html_book)
    check(result.returncode == 0, f"actual text/html lost tolerant parsing: {result.stderr!r}")
    for suffix in (".mobi", ".azw", ".azw3"):
        family_book = root / ("local-family" + suffix)
        shutil.copyfile(samples / "format-original.mobi", family_book)
        result = run("--inspect", family_book)
        check(result.returncode == 0, f"MOBI-family extension failed: {suffix}: {result.stderr!r}")
    drm_result = run("--inspect", samples / "format-drm.mobi")
    check(drm_result.returncode == 3, "Encrypted MOBI must be rejected")
    check(b"encrypt" in drm_result.stderr.lower() or b"drm" in drm_result.stderr.lower(),
          "Encrypted MOBI must report its unsupported protection")
    # Corrupt the bytes of a stored member while retaining its original CRC.
    archive = root / "corrupt.fb2.zip"
    with zipfile.ZipFile(archive, "w", zipfile.ZIP_STORED) as output:
        output.writestr("book.fb2", (samples / "format-original.fb2").read_bytes())
    content = bytearray(archive.read_bytes())
    payload = 30 + struct.unpack_from("<H", content, 26)[0] + struct.unpack_from("<H", content, 28)[0]
    target = content.index(b"First heading", payload)
    content[target] = ord("X")  # The FB2 stays well-formed if CRC validation is skipped.
    archive.write_bytes(content)
    corrupt_result = run("--inspect", archive)
    check(corrupt_result.returncode == 3 and b"CRC" in corrupt_result.stderr,
          "corrupt ZIP CRC was not rejected by archive validation")

    # Set the encrypted bit on both the local and central headers.
    archive = root / "encrypted.fb2.zip"
    with zipfile.ZipFile(archive, "w", zipfile.ZIP_STORED) as output:
        output.writestr("book.fb2", (samples / "format-original.fb2").read_bytes())
    content = bytearray(archive.read_bytes())
    central = content.index(b"PK\x01\x02")
    content[6] |= 1
    content[central + 8] |= 1
    archive.write_bytes(content)
    check(run("--inspect", archive).returncode == 3, "encrypted ZIP accepted")

    for comic in (samples / "comic-demo.cbz", samples / "comic-demo.cb7", samples / "comic-demo"):
        inspected = run("--inspect", "--state-dir", state, comic)
        check(inspected.returncode == 0 and "Pages: 3" in inspected.stdout.decode("utf-8"), "Comic index-only inspection")
        check(not state.exists(), "Comic inspect created state")
    # Signature/package markers take precedence over misleading suffixes. Text
    # and Markdown remain extension-selected when no strong signature exists.
    for suffix in ("fb2", "epub", "mobi", "rtf", "doc", "docx", "odt", "chm"):
        renamed = root / "renamed.cbz"
        shutil.copyfile(samples / ("format-original." + suffix), renamed)
        detected = run("--inspect", "--no-state", renamed)
        expected = "FB2" if suffix == "fb2" else suffix.upper()
        check(detected.returncode == 0 and ("Format: " + expected) in detected.stdout.decode("utf-8"),
              f"Renamed {suffix} was not identified from contents: {detected.stderr!r}")
    moved_docx = root / "moved-main-part.dat"
    with zipfile.ZipFile(samples / "format-original.docx") as source, zipfile.ZipFile(moved_docx, "w") as target:
        for member in source.infolist():
            name = member.filename.replace("word/document.xml", "word/body.xml").replace("word/_rels/document.xml.rels", "word/_rels/body.xml.rels")
            data = source.read(member)
            if member.filename in ("[Content_Types].xml", "_rels/.rels"):
                data = data.replace(b"word/document.xml", b"word/body.xml")
            target.writestr(name, data)
    moved = run("--inspect", "--no-state", moved_docx)
    check(moved.returncode == 0 and b"Format: DOCX" in moved.stdout, f"Relocated DOCX main part failed: {moved.stderr!r}")

    for suffix in ("cb7", "7z", "cbr", "rar", "dat", "epub"):
        renamed = root / ("renamed." + suffix)
        shutil.copyfile(samples / "comic-demo.cbz", renamed)
        detected = run("--inspect", "--no-state", renamed)
        check(detected.returncode == 0 and b"Format: CBZ" in detected.stdout and b"Pages: 3" in detected.stdout,
              f"Renamed ZIP comic failed: {suffix}: {detected.stderr!r}")

    for suffix in ("cb7", "7z", "cbz", "epub", "txt", "dat"):
        renamed = root / ("renamed-seven." + suffix)
        shutil.copyfile(samples / "comic-demo.cb7", renamed)
        detected = run("--inspect", "--state-dir", state, renamed)
        check(detected.returncode == 0 and b"Format: CB7" in detected.stdout and b"Pages: 3" in detected.stdout,
              f"Content-detected CB7 failed: {suffix}: {detected.stderr!r}")
        check(not state.exists(), "CB7 inspection created reading state")

    book = root / "книга.fb2"
    shutil.copyfile(samples / "format-original.fb2", book)
    check(run("--inspect", book).returncode == 0, "Unicode book path")
    check(run("--inspect", samples / "format-invalid.fb2").returncode == 3, "invalid book exit")
    check(run("--inspect", root / "missing.fb2").returncode == 3, "missing book exit")
    check(run("--inspect", "--", "--help").returncode == 3, "end of options")
print("CLI process tests passed")
