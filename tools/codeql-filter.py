#!/usr/bin/env python3
"""Drops CodeQL alerts that belong to upstream 7-Zip or to generated files.

    codeql-filter.py <directory of .sarif files>

CodeQL analyzes everything the build compiles, external/7zip included, and
for compiled languages it doesn't apply paths-ignore. This keeps an alert
when it's reported in 7zfm-qt's own code, or when its data flow passes
through src/ on the way to 7-Zip's code (as when our code hands a bad length
to a 7-Zip helper). Everything else under external/ or build/ is dropped.
"""
import json
import os
import sys

OURS = ('src/', 'tools/', 'tests/')
NOT_OURS = ('external/', 'build/')


def uri_of(location):
    return location.get('physicalLocation', {}).get('artifactLocation', {}).get('uri', '')


def all_uris(result):
    for loc in result.get('locations') or []:
        yield uri_of(loc)
    for loc in result.get('relatedLocations') or []:
        yield uri_of(loc)
    for flow in result.get('codeFlows') or []:
        for thread in flow.get('threadFlows') or []:
            for step in thread.get('locations') or []:
                yield uri_of(step.get('location', {}))


def keep(result):
    locations = result.get('locations') or []
    primary = uri_of(locations[0]) if locations else ''
    if not primary.startswith(NOT_OURS):
        return True
    return any(u.startswith(OURS) for u in all_uris(result))


def main():
    folder = sys.argv[1]
    for name in sorted(os.listdir(folder)):
        if not name.endswith('.sarif'):
            continue
        path = os.path.join(folder, name)
        with open(path, encoding='utf-8') as f:
            sarif = json.load(f)
        kept = dropped = 0
        for run in sarif.get('runs', []):
            results = run.get('results') or []
            mine = [r for r in results if keep(r)]
            kept += len(mine)
            dropped += len(results) - len(mine)
            run['results'] = mine
        with open(path, 'w', encoding='utf-8') as f:
            json.dump(sarif, f)
        print(f'{name}: kept {kept} alerts, dropped {dropped} in external/ or build/')


if __name__ == '__main__':
    main()
