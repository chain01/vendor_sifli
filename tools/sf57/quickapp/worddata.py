# SPDX-License-Identifier: Apache-2.0
"""Move the dictionary's large JS literal to 26 read-only QuickApp assets."""
import bisect
import json
import re
import string


def split_dictionary(src):
    for name in ('manifest.json', 'manifest-watch.json'):
        mf = src/name
        m = json.loads(mf.read_text())
        m['features'] = [{'name':'system.file'}]
        mf.write_text(json.dumps(m, ensure_ascii=False, indent=2))
    app = src/'app.js'
    app.write_text(app.read_text().replace('"features":[]','"features":[{"name":"system.file"}]'))
    path = src/'pages/index/index.js'
    js = path.read_text()
    literal = re.search(r'module.exports = ("a\|.*");', js)
    data = json.loads(re.sub(r'\\x([0-9a-fA-F]{2})', lambda m: '\\u00'+m[1], literal[1]))
    rows = data.split('\n')
    words = [r.split('|')[0] for r in rows]
    if len(rows) != 6530 or words != sorted(set(words)) or not all(re.fullmatch('[a-z]+', w) for w in words):
        raise ValueError("Unexpected dictionary content")
    # Keep a neighbor at either end for the original nearestIndex search.
    for c in string.ascii_lowercase:
        start = max(0, bisect.bisect_left(words,c)-1)
        end = bisect.bisect_left(words,chr(ord(c)+1))+1
        (src/f'common/{c}.txt').write_text('\n'.join(rows[start:end]))
    js = js[:literal.start(1)]+'""'+js[literal.end(1):]
    js = js.replace('const RAW = __webpack_require__("./src/common/worddata.js");', '''
                        let RAW = "", initial = "";
                        function select(c, text) {
                            initial = c;
                            RAW = text;
                            lines = keys = null;
                        }''')
    js = js.replace('size: size,', '''select: select,
                            ready: function(c) { return initial === c; },
                            size: function() { return 6530; },''', 1)
    js = js.replace('const index = dict.find(q);', '''
                                const letter = q[0];
                                if (!dict.ready(letter)) {
                                    const io = $app_require$1("@app-module/system.file");
                                    const file = io.default || io;
                                    this.state = "idle";
                                    this.hintWord = "";
                                    file.readText({
                                        uri: "/common/" + letter + ".txt",
                                        success: res => {
                                            if (this.input[0] !== letter) return;
                                            dict.select(letter, res.text);
                                            this.refresh();
                                        },
                                        fail: () => {
                                            if (this.input[0] !== letter) return;
                                            this.word = "词库读取失败";
                                            this.phonetic = this.defText = this.noteText = "";
                                            this.state = "hit";
                                        },
                                        complete: function() {}
                                    });
                                    return;
                                }
                                const index = dict.find(q);''')
    js = js.replace('fontWeight: "bold"', 'fontWeight: "normal"')
    js = js.replace('height: "200px"', 'height: "144px"')
    path.write_text(js)
