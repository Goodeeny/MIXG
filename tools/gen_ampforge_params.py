#!/usr/bin/env python3
# Генерирует C++ ParamDesc[] в ПОРЯДКЕ ENUM Parameters (ChainParameters.hpp),
# беря метаданные (name/unit/ranges/hints) из initParameter switch
# (ChainPlugin.cpp). Порядок enum критичен: индекс массива = значение параметра.
import re, sys

PARAMS = sys.argv[1] if len(sys.argv) > 1 else '/home/goodeeny/Desktop/AmpForge/plugins/05-chain-headless/ChainParameters.hpp'
PLUGIN = sys.argv[2] if len(sys.argv) > 2 else '/home/goodeeny/Desktop/AmpForge/plugins/05-chain-headless/ChainPlugin.cpp'

# 1) Порядок enum.
pt = open(PARAMS).read()
em = re.search(r'enum Parameters\s*\{(.*?)\};', pt, re.S)
if not em:
    sys.exit('enum Parameters не найден')
ebody = re.sub(r'//[^\n]*', '', em.group(1))
order = []
for x in re.findall(r'\b(kParam\w+)\b', ebody):
    if x == 'kParamCount':
        continue
    if x not in order:
        order.append(x)

# 2) Метаданные из initParameter.
pt = open(PLUGIN).read()
start = pt.index('void initParameter(')
end = pt.index('float getParameterValue(')
body = pt[start:end]
parts = re.split(r'case (kParam\w+):', body)
meta = {}
for i in range(1, len(parts), 2):
    name = parts[i]; blk = parts[i+1]
    def grab(key):
        m = re.search(key + r'\s*=\s*"([^"]*)"', blk)
        return m.group(1) if m else None
    def num(key):
        m = re.search(r'ranges\.' + key + r'\s*=\s*(-?\d+(?:\.\d+)?)f', blk)
        if m: return m.group(1)
        m = re.search(r'ranges\.' + key + r'\s*=\s*float\(([\w:]+)', blk)
        if m:
            nm = m.group(1).replace('ampforge::', '')
            return {'kScaleCount': '2', 'kSyncDivisionCount': '7', 'kAmpVoicingCount': '3'}.get(nm)
        return None
    meta[name] = dict(
        disp=grab('parameter.name'), unit=grab('parameter.unit') or '',
        d=num('def'), mn=num('min'), mx=num('max'),
        b='kParameterIsBoolean' in blk, i='kParameterIsInteger' in blk)

def flt(x):
    if x is None: return '0.0'
    return x if ('.' in x or 'e' in x.lower()) else x + '.0'

for name in order:
    m = meta.get(name)
    if not m:
        print(f'// !! {name}: нет метаданных', file=sys.stderr)
        m = dict(disp=name, unit='', d='0', mn='0', mx='1', b=False, i=False)
    kind = '1' if (m['b'] or m['i']) else '0'
    disp = (m['disp'] or name).replace('"', '')
    unit = (m['unit'] or '').replace('"', '')
    print(f'    {{ "{disp}", {flt(m["mn"])}f, {flt(m["mx"])}f, {flt(m["d"])}f, {kind}, 0, "{unit}", nullptr }},')
print(f'// {len(order)} параметров (порядок enum)', file=sys.stderr)
