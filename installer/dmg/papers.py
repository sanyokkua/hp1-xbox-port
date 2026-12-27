#!/usr/bin/python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The porting kit authors
"""The papers beside the installer in the DMG, made from the port's own documents.   papers.py <port> <out dir>

  "What's new.txt"            from CHANGELOG.md
  Read me first.html          from read-me.md beside this script, filled in from the README and docs/player-guide.md
  Credits and licenses.html   from the README's sections Credits and License
pack_dmg.sh turns the .html files into PDFs. The Markdown is the simple kind the documents use: headings, paragraphs, lists, tables,
code, links, pictures, bold. "<!-- page -->" starts a new page."""
import base64, glob, html, json, os, re, sys

STYLE = '''body{font:11pt/1.45 -apple-system,Helvetica;color:#1d1d1f;margin:0}h1{font-size:23pt;margin:0 0 10pt}h1 img{height:48pt;vertical-align:middle;margin-right:10pt}
h2{font-size:15pt;margin:15pt 0 6pt;padding-bottom:3pt;border-bottom:1.5pt solid #0a66c2}h3{font-size:12pt;margin:11pt 0 4pt}
p,ul,ol{margin:6pt 0}li{margin:3pt 0}table{border-collapse:collapse;width:calc(100% - 2pt);margin:8pt 0;font-size:10pt}td,th{border:.5pt solid #ccc;padding:3.5pt 7pt;text-align:left;vertical-align:top}
th{background:#eef3f9}td:first-child{background:#f7f7f9;font-weight:600}tr,pre,li,.picture,.keep{break-inside:avoid}.page{break-before:page}a{color:#0a66c2}
code{font:9.5pt Menlo;background:#f0f0f3;padding:1pt 3pt;border-radius:3pt}pre{font:8.8pt/1.4 Menlo;background:#f0f0f3;padding:8pt;border-radius:5pt;white-space:pre-wrap}
.picture{text-align:center}.picture img{border-radius:5pt}'''
TYPES = {'.webp': 'webp', '.png': 'png', '.jpg': 'jpeg', '.svg': 'svg+xml'}
ITEM = r'(\d+\.|-) +(.*)'


def read(path):
    with open(path, encoding='utf-8') as f:
        return f.read()


def app_name(config):
    """The installer app's name, as build_installer.sh makes it."""
    return '%s - Installer %s' % (config.get('installer_name') or config['title'], config['version'])


def image(path, attributes=''):
    with open(path, 'rb') as f:
        data = base64.b64encode(f.read()).decode()
    return '<img src="data:image/%s;base64,%s"%s>' % (TYPES[os.path.splitext(path)[1]], data, attributes)


def inline(text, base):
    """Code, links and bold; a relative link leads to the file on GitHub."""
    kept = []

    def keep(m):
        kept.append('<code>%s</code>' % m.group(1))
        return '\0%d\0' % (len(kept) - 1)

    def link(m):
        target = m.group(2) if re.match(r'[a-z]+:', m.group(2)) else base + '/' + m.group(2)
        return '<a href="%s">%s</a>' % (target.replace('"', '%22'), m.group(1))
    text = re.sub(r'`([^`]+)`', keep, html.escape(text, quote=False))
    text = re.sub(r'\*\*(.+?)\*\*', r'<b>\1</b>', re.sub(r'\[([^\]]+)\]\(([^)\s]+)\)', link, text))
    return re.sub('\0(\\d+)\0', lambda m: kept[int(m.group(1))], text)


def to_html(text, folder, base, icon=''):
    """A page of `text`; pictures are read relative to `folder`."""
    lines, out, i, page = text.split('\n'), [], 0, ''
    starts = []             # (place in out, ' page' for a new page) of each heading
    while i < len(lines):
        line = lines[i]
        i += 1
        heading, picture = re.match(r'(#{1,3}) (.+)', line), re.fullmatch(r'!\[([^\]]*)\]\(([^)\s]+)\)\s*', line)
        if line.strip() == '<!-- page -->':
            page = ' page'
        elif not line.strip():
            continue
        elif line.startswith('```'):
            end = lines.index('```', i)
            out.append('<pre>%s</pre>' % html.escape('\n'.join(lines[i:end])))
            i = end + 1
        elif heading:
            n = len(heading.group(1))
            out.append('<h%d>%s%s</h%d>' % (n, image(icon) if n == 1 and icon else '', inline(heading.group(2), base), n))
            starts.append((len(out) - 1, page))
            page = ''
        elif picture:
            path = picture.group(2)
            width = 32 if '/macos/' in path else 50 if re.search('-installer-|-settings-', path) else 56
            out.append('<p class="picture">%s</p>' % image(os.path.join(folder, path), ' width="%d%%" alt="%s"' % (width, html.escape(picture.group(1)))))
        elif line.startswith('|'):
            rows = [line]
            while i < len(lines) and lines[i].startswith('|'):
                rows.append(lines[i])
                i += 1
            rows = [[inline(c.strip(), base) for c in r.strip().strip('|').split('|')] for r in rows]
            head = ['<tr><th>%s</th></tr>' % '</th><th>'.join(rows[0])] if any(rows[0]) else []
            out.append('\n'.join(['<table>'] + head + ['<tr><td>%s</td></tr>' % '</td><td>'.join(r) for r in rows[2:]] + ['</table>']))
        elif re.match(ITEM, line):
            first, items = re.match(ITEM, line).group(1), []
            i -= 1
            while i < len(lines) and (re.match(ITEM, lines[i]) or items and re.match(r'  +\S', lines[i])):
                m = re.match(ITEM, lines[i])
                if m and (m.group(1) == '-') != (first == '-'):
                    break
                if m:
                    items.append(m.group(2))
                else:
                    items[-1] += ' ' + lines[i].strip()
                i += 1
            tag = 'ul' if first == '-' else 'ol'
            out.append('<%s%s>%s</%s>' % (tag, '' if first == '-' else ' start="%s"' % first[:-1],
                                          ''.join('<li>%s</li>' % inline(t, base) for t in items), tag))
        else:
            while i < len(lines) and re.match(r'[^\s#|`!<-]', lines[i]) and not re.match(ITEM, lines[i]):      # a wrapped paragraph
                line += ' ' + lines[i].strip()
                i += 1
            out.append('<p>%s</p>' % inline(line, base))
    # WebKit ignores "break-after: avoid": a heading and the block after it are one box, so no heading stands alone at the end of a page
    for at, page in starts:
        out[at] = '<div class="keep%s">%s' % (page, out[at])
        out[min(at + 1, len(out) - 1)] += '</div>'
    return '<!doctype html><meta charset="utf-8"><style>%s</style>\n%s\n' % (STYLE, '\n'.join(out))


def news(changelog, name):
    """The changelog as plain text, without the unreleased part."""
    text = re.sub(r'\n[ ]+(?=[^\s-])', ' ', changelog)                                   # wrapped lines
    text = re.sub(r'\[([^\]]+)\]\([^)\s]+\)', r'\1', text).replace('**', '').replace('`', '')
    parts = [p for p in re.split(r'^## ', text, flags=re.M)[1:] if re.match(r'v?\d', p)]
    out = ["What's new in %s" % name]
    for part in parts:
        head, _, body = part.partition('\n')
        body = re.sub(r'^### (.+?) *\n+', lambda m: m.group(1).upper() + '\n', body.strip(), flags=re.M)
        out.append('%s\n%s\n\n%s' % (head.strip(), '=' * len(head.strip()), body))
    return '\n\n\n'.join(out) + '\n'


def section(text, heading, ends=r'^## |\Z', starts=''):
    """The part of a document under a heading; from the line `starts` to the line `ends` when given."""
    m = re.search(r'^## %s *\n(.*?)(?=^## |\Z)' % heading, text, re.S | re.M)
    m = m and re.search(r'%s(.*?)(?=%s)' % (starts, ends), m.group(1) + '\n## ', re.S | re.M)
    if not m:
        sys.exit('papers.py: a document has no section "%s" as the template gives it' % heading)
    return m.group(1).strip()


def absolute(text, document, base):
    """The text with its relative links leading to GitHub, without its pictures."""
    def link(m):
        target = m.group(1)
        if re.match(r'[a-z]+:', target):
            return m.group(0)
        return '](%s/%s)' % (base, document + target if target[0] == '#' else os.path.normpath(os.path.join(os.path.dirname(document), target)))
    text = re.sub(r'^!\[.*\n?', '', text, flags=re.M)
    return re.sub(r'\]\(([^)\s]+)\)', link, text)


def read_me(port, config, base):
    readme, guide = read(os.path.join(port, 'README.md')), read(os.path.join(port, 'docs/player-guide.md'))
    install = section(readme, 'Install')
    first = re.search(r'^\*\*First start:\*\*.*(?:\n(?=[^\s#|>-]).*)*', install, re.M)
    if config.get('platform') == 'Xbox 360' and not first:
        sys.exit('papers.py: README.md: Install needs the paragraph "**First start:** ..." (Xbox 360): when the graphics are prepared, and how long it takes')
    first = first.group(0) if first else ''
    time = re.search(r'It takes [^\n]*?\.(?=\s|$)', install.replace(first, ''))
    leave = re.search(r'To quit,.*?(?=\n\s*\n|\Z)', section(guide, 'Saving and quitting'), re.S)
    if not leave:
        sys.exit('papers.py: docs/player-guide.md: Saving and quitting needs the sentence "To quit, ..." and what happens to the progress')
    disc = "disc image or the folder with the game's files" if config.get('accepts', {}).get('folders') else 'disc image'
    values = {'title': config['title'], 'installer': app_name(config), 'source': config['source'], 'docs': base + '/docs',
              'time': time.group(0) if time else '', 'first_start': absolute(' '.join(first.split()), 'README.md', base),
              'need': absolute(section(readme, 'Install', r'^\*\*Steps:', r'^\*\*You need:\*\*'), 'README.md', base),
              'disc': disc, 'quit': absolute(' '.join(leave.group(0).split()), 'docs/player-guide.md', base),
              'controls': absolute(section(readme, 'Controls and settings'), 'README.md', base),
              'issues': absolute(section(readme, 'Known issues'), 'README.md', base),
              'folders': absolute(section(guide, 'Files and folders'), 'docs/player-guide.md', base),
              'update': absolute(section(guide, 'Update and remove'), 'docs/player-guide.md', base)}

    def picture(m):
        name = m.group(1)
        found = sorted(glob.glob(os.path.join(glob.escape(port), 'docs/screenshots', name + '.*' if '/' in name else '*/*-%s-*' % name)))
        return '![%s](%s)' % (name, found[0]) if found else ''
    text = re.sub(r'\{picture (\S+)\}', picture, read(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'read-me.md')))
    return re.sub(r'\{(\w+)\}', lambda m: values[m.group(1)], text)


def main(port, out):
    config = json.loads(read(os.path.join(port, 'installer/installer.json')))
    name, base = '%s for Mac' % config['title'], '%s/blob/v%s' % (config['source'], config['version'])
    icon = os.path.join(port, 'installer/icon.svg')
    icon = icon if os.path.isfile(icon) else ''
    readme = read(os.path.join(port, 'README.md'))
    credits = '# Credits and licenses\n\n%s, version %s. It uses the work of these projects. Thank you.\n\n## Credits\n\n%s\n\n## License\n\n%s\n' % (
        name, config['version'], section(readme, 'Credits'), section(readme, 'License'))
    credits += '\n## License texts\n\nThe full texts are inside the installer app. Right-click it, choose **Show Package Contents** and open ' \
               '`Contents/Resources/kit/licenses`.\n'
    for path, text in (('Read me first.html', to_html(read_me(port, config, base), '', base, icon)),
                       ('Credits and licenses.html', to_html(credits, port, base, icon))):
        with open(os.path.join(out, path), 'w', encoding='utf-8') as f:
            f.write(text)
    with open(os.path.join(out, "What's new.txt"), 'w', encoding='utf-8-sig') as f:      # the mark tells TextEdit that it is UTF-8
        f.write(news(read(os.path.join(port, 'CHANGELOG.md')), name))


if __name__ == '__main__':
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(*sys.argv[1:])
