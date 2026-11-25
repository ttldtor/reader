# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0

"""Create original Reader office-format samples without an Office installation.

Writes format-original.docx and .odt/.rtf to --output-dir (default: this checkout's samples).
Existing generated sample files are replaced atomically. Reads the original
samples/format-picture.png only; no network, UI, converter or reading state.
Exit codes: 0 created samples/help, 1 input/write error, 2 invalid arguments.
"""
from __future__ import annotations

import argparse
import io
import os
import struct
from pathlib import Path
import tempfile
from xml.sax.saxutils import escape
import zipfile

ROOT = Path(__file__).resolve().parents[1]
WORD = 'http://schemas.openxmlformats.org/wordprocessingml/2006/main'
REL = 'http://schemas.openxmlformats.org/officeDocument/2006/relationships'
PACKAGE_REL = 'http://schemas.openxmlformats.org/package/2006/relationships'
CONTENT = 'application/vnd.openxmlformats-officedocument.wordprocessingml.'
COPYRIGHT = 'Copyright (c) 2026 ttldtor. SPDX-License-Identifier: BSL-1.0'


def archive_bytes(members: dict[str, bytes]) -> bytes:
    result = io.BytesIO()

    with zipfile.ZipFile(result, 'w') as archive:
        for name, data in members.items():
            info = zipfile.ZipInfo(name, date_time=(2026, 1, 1, 0, 0, 0))
            info.compress_type = zipfile.ZIP_STORED if name == 'mimetype' else zipfile.ZIP_DEFLATED
            info.create_system = 0
            archive.writestr(info, data)

    return result.getvalue()


def paragraph(text: str, style: str = '') -> str:
    properties = '<w:pPr><w:pStyle w:val="' + style + '"/></w:pPr>' if style else ''
    return '<w:p>' + properties + '<w:r><w:t xml:space="preserve">' + escape(text) + '</w:t></w:r></w:p>'


def make_docx() -> bytes:
    picture = (ROOT / 'samples/format-picture.png').read_bytes()
    body = paragraph('OPENING DOCX', 'Heading1')
    body += paragraph('Original Reader text: café, Привет and 界. Notes, code and pictures are native.')
    body += '''<w:p><w:r><w:drawing><wp:inline distT="0" distB="0" distL="0" distR="0">
<wp:extent cx="914400" cy="457200"/><wp:docPr id="1" name="Original pixels" descr="Original test pixels"/>
<wp:cNvGraphicFramePr><a:graphicFrameLocks noChangeAspect="1"/></wp:cNvGraphicFramePr>
<a:graphic><a:graphicData uri="http://schemas.openxmlformats.org/drawingml/2006/picture"><pic:pic>
<pic:nvPicPr><pic:cNvPr id="0" name="picture.png"/><pic:cNvPicPr/></pic:nvPicPr>
<pic:blipFill><a:blip r:embed="rPicture"/><a:stretch><a:fillRect/></a:stretch></pic:blipFill>
<pic:spPr><a:xfrm><a:off x="0" y="0"/><a:ext cx="914400" cy="457200"/></a:xfrm>
<a:prstGeom prst="rect"><a:avLst/></a:prstGeom></pic:spPr>
</pic:pic></a:graphicData></a:graphic></wp:inline></w:drawing></w:r></w:p>'''
    body += '''<w:p><w:hyperlink w:anchor="destination"><w:r><w:t>Jump to target</w:t></w:r></w:hyperlink>
<w:r><w:t xml:space="preserve">. A note</w:t><w:footnoteReference w:id="1"/></w:r></w:p>'''
    body += paragraph('Code example', 'Heading2')
    body += '''<w:p><w:pPr><w:pStyle w:val="Code"/></w:pPr>
<w:r><w:t>for number in range(3):</w:t><w:br/><w:t xml:space="preserve">    print(number)</w:t></w:r></w:p>'''
    for index in range(45):
        body += paragraph('Ordinary paragraph ' + str(index) + '. Original sample text.')
    body += '''<w:p><w:pPr><w:pStyle w:val="Heading2"/></w:pPr>
<w:bookmarkStart w:id="1" w:name="destination"/><w:r><w:t>Destination</w:t></w:r><w:bookmarkEnd w:id="1"/></w:p>'''
    body += paragraph('TARGET needle appears here.')
    body += paragraph(COPYRIGHT)
    namespaces = ('xmlns:w="' + WORD + '" xmlns:r="' + REL + '" '
                  'xmlns:wp="http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing" '
                  'xmlns:a="http://schemas.openxmlformats.org/drawingml/2006/main" '
                  'xmlns:pic="http://schemas.openxmlformats.org/drawingml/2006/picture"')
    main = '<w:document ' + namespaces + '><w:body>' + body + '<w:sectPr/></w:body></w:document>'
    styles = '<w:styles xmlns:w="' + WORD + '">'
    styles += '''<w:style w:type="paragraph" w:styleId="Normal" w:default="1"><w:name w:val="Normal"/></w:style>
<w:style w:type="paragraph" w:styleId="Heading1"><w:name w:val="Heading 1"/><w:basedOn w:val="Normal"/>
<w:pPr><w:outlineLvl w:val="0"/></w:pPr><w:rPr><w:b/></w:rPr></w:style>
<w:style w:type="paragraph" w:styleId="Heading2"><w:name w:val="Heading 2"/><w:basedOn w:val="Normal"/>
<w:pPr><w:outlineLvl w:val="1"/></w:pPr><w:rPr><w:b/></w:rPr></w:style>
<w:style w:type="paragraph" w:styleId="Code"><w:name w:val="Code"/><w:basedOn w:val="Normal"/>
<w:rPr><w:rFonts w:ascii="Consolas" w:hAnsi="Consolas"/></w:rPr></w:style></w:styles>'''
    notes = '<w:footnotes xmlns:w="' + WORD + '"><w:footnote w:id="1">' + paragraph(
        'Original footnote text. Use Back to return.') + '</w:footnote></w:footnotes>'
    root_rels = '<Relationships xmlns="' + PACKAGE_REL + '"><Relationship Id="rMain" Type="' + REL + (
        '/officeDocument" Target="word/document.xml"/><Relationship Id="rCore" '
        'Type="http://schemas.openxmlformats.org/package/2006/relationships/metadata/core-properties" '
        'Target="docProps/core.xml"/></Relationships>')
    rels = '<Relationships xmlns="' + PACKAGE_REL + '">'
    for name, kind, target in [('rPicture', 'image', 'media/picture.png'),
                               ('rStyles', 'styles', 'styles.xml'), ('rNotes', 'footnotes', 'footnotes.xml')]:
        rels += '<Relationship Id="' + name + '" Type="' + REL + '/' + kind + '" Target="' + target + '"/>'
    rels += '</Relationships>'
    types = '''<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">
<Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>
<Default Extension="xml" ContentType="application/xml"/><Default Extension="png" ContentType="image/png"/>'''
    for part, kind in [('document', 'document.main'), ('styles', 'styles'), ('footnotes', 'footnotes')]:
        types += '<Override PartName="/word/' + part + '.xml" ContentType="' + CONTENT + kind + '+xml"/>'
    types += ('<Override PartName="/docProps/core.xml" '
              'ContentType="application/vnd.openxmlformats-package.core-properties+xml"/></Types>')
    core = '''<cp:coreProperties xmlns:cp="http://schemas.openxmlformats.org/package/2006/metadata/core-properties"
xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:title>Reader DOCX Python demonstration</dc:title>
<dc:creator>ttldtor</dc:creator><dc:description>''' + COPYRIGHT + '</dc:description></cp:coreProperties>'
    text = {'[Content_Types].xml': types, '_rels/.rels': root_rels, 'word/document.xml': main,
            'word/_rels/document.xml.rels': rels, 'word/styles.xml': styles,
            'word/footnotes.xml': notes, 'docProps/core.xml': core}
    members = {name: value.encode('utf-8') for name, value in text.items()}
    members['word/media/picture.png'] = picture
    return archive_bytes(members)



def make_odt() -> bytes:
    ns = {
        'office': 'urn:oasis:names:tc:opendocument:xmlns:office:1.0',
        'text': 'urn:oasis:names:tc:opendocument:xmlns:text:1.0',
        'style': 'urn:oasis:names:tc:opendocument:xmlns:style:1.0',
        'draw': 'urn:oasis:names:tc:opendocument:xmlns:drawing:1.0',
        'fo': 'urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0',
        'svg': 'urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0',
        'xlink': 'http://www.w3.org/1999/xlink',
        'dc': 'http://purl.org/dc/elements/1.1/',
    }
    namespaces = ' '.join('xmlns:' + key + '="' + value + '"' for key, value in ns.items())
    body = '<text:h text:outline-level="1">OPENING ODT</text:h>'
    body += '<text:p>Original Reader text: café, Привет and 界.</text:p>'
    body += '<text:p><draw:frame draw:name="Original pixels" svg:width="2cm" svg:height="1cm">'
    body += '<draw:image xlink:href="Pictures/picture.png" xlink:type="simple"/></draw:frame></text:p>'
    body += '<text:p><text:a xlink:href="#destination">Jump to target</text:a>. A note'
    body += '<text:note text:id="note1" text:note-class="footnote"><text:note-citation>1</text:note-citation>'
    body += '<text:note-body><text:p>Original footnote text.</text:p></text:note-body></text:note></text:p>'
    body += '<text:h text:outline-level="2">Code example</text:h>'
    body += '<text:p text:style-name="Code">for number in range(3):<text:line-break/>'
    body += '<text:s text:c="4"/>print(number)</text:p>'
    for index in range(45):
        body += '<text:p>Ordinary paragraph ' + str(index) + '. Original sample text.</text:p>'
    body += '<text:h text:outline-level="2"><text:bookmark text:name="destination"/>Destination</text:h>'
    body += '<text:p>TARGET needle</text:p><text:p>' + COPYRIGHT + '</text:p>'
    styles = '<style:style style:name="Code" style:family="paragraph"/>'
    content = '<office:document-content ' + namespaces + ' office:version="1.3">'
    content += '<office:automatic-styles>' + styles + '</office:automatic-styles>'
    content += '<office:body><office:text>' + body + '</office:text></office:body></office:document-content>'
    meta = '<office:document-meta ' + namespaces + ' office:version="1.3"><office:meta>'
    meta += '<dc:title>Reader ODT Python demonstration</dc:title><dc:creator>ttldtor</dc:creator>'
    meta += '</office:meta></office:document-meta>'
    mime = 'application/vnd.oasis.opendocument.text'
    manifest = '<manifest:manifest xmlns:manifest="urn:oasis:names:tc:opendocument:xmlns:manifest:1.0" manifest:version="1.3">'
    for name, media in [('/', mime), ('content.xml', 'text/xml'), ('meta.xml', 'text/xml'),
                        ('Pictures/picture.png', 'image/png')]:
        manifest += '<manifest:file-entry manifest:full-path="' + name + '" manifest:media-type="' + media + '"/>'
    manifest += '</manifest:manifest>'
    return archive_bytes({'mimetype': mime.encode(), 'content.xml': content.encode('utf-8'),
                          'meta.xml': meta.encode('utf-8'), 'META-INF/manifest.xml': manifest.encode('utf-8'),
                          'Pictures/picture.png': (ROOT / 'samples/format-picture.png').read_bytes()})


def rtf_text(text: str) -> str:
    result = []
    for character in text:
        value = ord(character)
        if character in '\\{}':
            result.append('\\' + character)
        elif value < 128:
            result.append(character)
        else:
            encoded = character.encode('utf-16-le')
            for offset in range(0, len(encoded), 2):
                unit = int.from_bytes(encoded[offset:offset + 2], 'little')
                result.append('\\u' + str(unit if unit < 32768 else unit - 65536) + '?')
    return ''.join(result)


def make_rtf() -> bytes:
    picture = (ROOT / 'samples/format-picture.png').read_bytes()
    width, height = struct.unpack('>II', picture[16:24])
    body = r'{\pard\s1 OPENING RTF\par}'
    body += r'{\pard ' + rtf_text('Original Reader text: café, Привет and 界.') + r'\par}'
    body += r'{\pict\pngblip\picw' + str(width) + r'\pich' + str(height) + '\n'
    encoded = picture.hex()
    body += '\n'.join(encoded[offset:offset + 96] for offset in range(0, len(encoded), 96)) + '}'
    body += r'{\pard{\field{\*\fldinst HYPERLINK \\l "destination"}{\fldrslt Jump to target}}. A note'
    body += r'{\footnote Original footnote text.\par}\par}'
    body += r'{\pard\s3 Code example\par}'
    body += r'{\pard\s2 for number in range(3):\line     print(number)\par}'
    for index in range(45):
        body += r'{\pard Ordinary paragraph ' + str(index) + r'. Original sample text.\par}'
    body += r'{\pard\s3{\*\bkmkstart destination}Destination{\*\bkmkend destination}\par}'
    body += r'{\pard TARGET needle\par}{\pard ' + rtf_text(COPYRIGHT) + r'\par}'
    styles = r'{\stylesheet{\s0 Normal;}{\s1\outlinelevel0 Heading 1;}{\s2 Code;}{\s3\outlinelevel1 Heading 2;}}'
    info = r'{\info{\title Reader RTF Python demonstration}{\author ttldtor}}'
    return (r'{\rtf1\ansi\ansicpg1252\uc1\deff0{\fonttbl{\f0\fmodern\fcharset0 Consolas;}}' +
            styles + info + body + '}').encode('ascii')

def write_sample(directory: Path, name: str, data: bytes) -> None:
    directory.mkdir(parents=True, exist_ok=True)
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(prefix='.reader-sample-', suffix='.tmp', dir=directory, delete=False) as output:
            temporary = Path(output.name)
            output.write(data)
        os.replace(temporary, directory / name)
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.ArgumentDefaultsHelpFormatter)
    parser.add_argument('--output-dir', type=Path, default=ROOT / 'samples', help='Directory for generated sample files.')
    parser.add_argument('--format', choices=['all', 'docx', 'odt', 'rtf'], default='all', help='Sample format to generate.')
    args = parser.parse_args()
    try:
        formats = {'docx': make_docx, 'odt': make_odt, 'rtf': make_rtf}
        for name, generate in formats.items():
            if args.format in ('all', name):
                write_sample(args.output_dir, 'format-original.' + name, generate())
    except (OSError, ValueError) as error:
        parser.exit(1, str(error) + '\n')
    print('Created ' + args.format + ' sample(s) in ' + str(args.output_dir))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
