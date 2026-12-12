# SPDX-License-Identifier: Apache-2.0
"""Specialize the pinned wearable samples for the rectangular 390 x 450 LCD."""
import re


def optimize_page(name, src):
    if name == 'multi_screen_todolist':
        for page in (src/'pages').glob('*/index.ux'):
            s = page.read_text()
            # The panel aspect ratio is 13/15. Preserve the rule order.
            s, removed = re.subn(r'@import "\./radio(?:LessThanHalf|MoreThanOne)\.css"[^;]+;', '', s)
            if removed != 2 or s.count('@import "./radioMoreThanHalf.css"') != 1:
                raise ValueError(f'Recheck media queries for {page.name}')
            page.write_text(s)
    elif name == 'dice':
        for page in (src/'pages').glob('*/*.ux'):
            # Both pages have alternate rules for round panels and 212px bands.
            s, removed = re.subn(r'@media\s*\((?:shape:\s*circle|width:\s*212)\)\s*\{(?:[^{}]|\{[^{}]*\})*\}', '', page.read_text())
            if removed != 2:
                raise ValueError(f'Recheck media queries for {page.name}')
            page.write_text(s)
    elif name == 'math':
        # Do not mirror defaults to storage before ma_exact is restored.
        app = src / 'app.ux'
        s = app.read_text()
        if s.count('\n    this.mirror()\n') != 1:
            raise ValueError('Recheck startup storage')
        app.write_text(s.replace('\n    this.mirror()\n', '\n'))
        # Use initial keyboard data and the cursor that refresh() would set.
        calc = src / 'pages/calc/calc.ux'
        s = calc.read_text()
        for old, new in [('keys: [],', 'keys: buildKeys(),'), ("shown: '0',", "shown: '|',"),
                         ('    this.keys = buildKeys()\n', '')]:
            if s.count(old) != 1:
                raise ValueError(f'Recheck calculator initialization: {old}')
            s = s.replace(old, new)
        calc.write_text(s)
        # The toolkit embeds base.css on each route. Keep matching classes
        # in order, including dynamic class names declared in the JS block.
        # A compound rule can also affect the last class alone on SF57.
        # Keep the whole rule if any of its classes occurs.
        css = (src/'common/style/base.css').read_text()
        css = re.sub(r'/\*.*?\*/', '', css, flags=re.S)
        rule = r'([^{}]+)\{([^{}]+)\}'
        rules = re.findall(rule, css)
        if re.sub(rule, '', css).strip() or any(
            not re.fullmatch(r'(?:\s*\.[\w-]+)+\s*', selector) for selector, _ in rules
        ):
            raise ValueError('Recheck math base selectors')
        for page in (src/'pages').glob('*/*.ux'):
            text = page.read_text()
            used = set(re.findall(r'[\w-]+', text.split('<style>')[0]))
            keep = [selector.strip()+' {'+body+'}' for selector, body in rules
                    if any(c in used for c in re.findall(r'\.([\w-]+)', selector))]
            page.write_text(text.replace("@import '../../common/style/base.css';", '\n'.join(keep)))
