#!/usr/bin/env bash
# 把附加功能包 + 固件作为附件追加到现有 GitHub Release（不删旧附件、不动 tag）
# 用法：GITHUB_TOKEN=xxx ./tools/upload-addons.sh
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TOKEN="${GITHUB_TOKEN:-}"
[ -n "$TOKEN" ] || { echo "need GITHUB_TOKEN" >&2; exit 1; }
REPO="openwrt-1983/ats-mini-cn-net"
API="https://api.github.com/repos/$REPO"

python3 - "$TOKEN" "$API" "$ROOT" <<'PY'
import sys, json, urllib.request, urllib.parse, os, hashlib
tok, api, root = sys.argv[1], sys.argv[2], sys.argv[3]
def req(url, method='GET', data=None, ctype=None):
    h={'Authorization':'token '+tok,'User-Agent':'ats-mini-uploader','Accept':'application/vnd.github+json'}
    if ctype: h['Content-Type']=ctype
    r=urllib.request.Request(url, data=data, headers=h, method=method)
    return urllib.request.urlopen(r, timeout=300)

rels=json.load(req(api+'/releases'))
tag=[r for r in rels if r['tag_name']=='ats-mini-cn-net']
if not tag: raise SystemExit('release not found')
rel=tag[0]
upload=rel['upload_url'].split('{')[0]
print('release', rel['tag_name'], 'id', rel['id'])

files=[
    (os.path.expanduser('~/Desktop/ats-mini-addons-20261202.tar.gz'), 'ats-mini-addons-20261202.tar.gz'),
    (os.path.join(root,'out/16M/ats-mini_16M.merged-b285.bin'), 'ats-mini_16M.merged-b285.bin'),
]
for path,name in files:
    if not os.path.isfile(path): raise SystemExit('missing: '+path)
    md5=hashlib.md5(open(path,'rb').read()).hexdigest()
    url=upload+'?'+urllib.parse.urlencode({'name':name})
    data=open(path,'rb').read()
    out=json.load(req(url, 'POST', data, 'application/octet-stream'))
    print('UPLOADED', name, out.get('size'), 'md5=', md5)
    print('  ', out.get('browser_download_url'))
PY
