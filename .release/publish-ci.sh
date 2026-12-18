#!/usr/bin/env bash
set -euo pipefail
bootstrap=$(realpath "$1")
source=$(realpath "$2")
cd "$bootstrap"
# The collect step has already required an explicit root audit and exact runtime/installer hashes.
readarray -t fields < <(python3 - "$bootstrap" <<'PY'
import json,pathlib,re,sys
p=pathlib.Path(sys.argv[1]);r=json.loads((p/'.release/request.json').read_text())
assert r['publish_release'] is True and r['prerelease'] is True
assert re.fullmatch(r'dsm232-7\.3-cameohax-[0-9a-f]{12}',r['release_tag'])
print(r['source_commit']);print(r['release_tag']);print(r['release_title']);print(r['repository'])
PY
)
commit=${fields[0]};tag=${fields[1]};title=${fields[2]};repository=${fields[3]}
[[ "$repository" == gpioblink/build-dsm232-docker ]]
[[ "$(git -C "$source" rev-parse HEAD)" == "$commit" ]]
# Preserve the actual locally tested source commit in the public repository.
git push origin "$commit:refs/heads/release-source/dsm232-7.3-${commit:0:12}"
python3 - "$bootstrap" "$commit" <<'PY'
import json,pathlib,sys
p=pathlib.Path(sys.argv[1]);commit=sys.argv[2]
hardware=json.loads((p/'.release/hardware-results.json').read_text())
text='Experimental DSM-232 Linux 7.3 cameo-hack USB image.\n\n'
text+='Build commit: `'+commit+'`\n\n'
text+='Extract the USB ZIP onto FAT32 media and use its README. The stock updater writes the kernel NAND partition and U-Boot boot settings; this is not a temporary USB boot.\n\n'
text+='The attached hardware-results.json records observed passes, failures and pending checks for the exact published kernel. Compilation and modeled tests do not prove physical peripheral operation.\n\n'
text+='Hardware audit supplied for this build:\n```json\n'+json.dumps(hardware,ensure_ascii=False,indent=2)+'\n```\n'
(p/'release-notes.md').write_text(text)
PY
if gh release view "$tag" --repo "$repository" >/dev/null 2>&1; then
  echo 'Refusing to overwrite an existing release' >&2;exit 1
fi
# Keep an incomplete upload private, then verify GitHub reports exact asset digests.
gh release create "$tag" --repo "$repository" --target "$commit" --title "$title" --notes-file "$bootstrap/release-notes.md" --prerelease --draft "$bootstrap"/release-dist/*
gh api "repos/$repository/releases/tags/$tag" > "$bootstrap/release-upload.json"
python3 - "$bootstrap" <<'PY'
import hashlib,json,pathlib,sys
p=pathlib.Path(sys.argv[1]);release=json.loads((p/'release-upload.json').read_text());assets={x['name']:x for x in release['assets']}
for f in (p/'release-dist').iterdir():
 if not f.is_file():continue
 asset=assets[f.name]
 assert asset['size']==f.stat().st_size
 assert asset.get('digest')=='sha256:'+hashlib.sha256(f.read_bytes()).hexdigest(),f.name
PY
gh release edit "$tag" --repo "$repository" --draft=false --prerelease
# Verify the automatically created tag points to the intended source commit.
gh api "repos/$repository/git/ref/tags/$tag" > "$bootstrap/release-tag.json"
python3 - "$bootstrap" "$commit" <<'PY'
import json,pathlib,sys
x=json.loads((pathlib.Path(sys.argv[1])/'release-tag.json').read_text())
assert x['object']['type']=='commit' and x['object']['sha']==sys.argv[2]
PY
