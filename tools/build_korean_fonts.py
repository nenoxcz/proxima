"""Prepare the bundled OFL Noto Sans KR for Proxima's non-variable rasterizer.

Run with Python 3 and fonttools 4.69.1. The base font keeps the full original
character map. Additional weights focus on Hangul, jamo and punctuation.
"""
from pathlib import Path
from concurrent.futures import ProcessPoolExecutor
from fontTools import subset
from fontTools.ttLib import TTFont
from fontTools.varLib.instancer import instantiateVariableFont

FONTS=Path(__file__).resolve().parents[1]/"third_party/fonts"
WEIGHTS={400:"Regular",500:"Medium",600:"SemiBold",700:"Bold"}

def generate(weight):
    font=TTFont(FONTS/"NotoSansKR-VF.ttf",recalcTimestamp=False)
    wanted=set(font.getBestCmap())
    if weight!=400:
        ranges=[(0x20,0x2af),(0x1100,0x11ff),(0x2000,0x206f),(0x3000,0x303f),(0x3130,0x318f),
                (0xa960,0xa97f),(0xac00,0xd7ff),(0xff00,0xffef)]
        wanted={cp for cp in wanted if any(a<=cp<=b for a,b in ranges)}
    options=subset.Options()
    options.layout_features=[]
    options.hinting=False
    options.name_IDs=["*"]
    options.name_languages=["*"]
    sub=subset.Subsetter(options)
    sub.populate(unicodes=wanted)
    sub.subset(font)
    instantiateVariableFont(font,{"wght":weight},inplace=True)
    for table in ("GSUB","GDEF","GPOS","BASE","vhea","vmtx","STAT","VORG","DSIG"):
        if table in font: del font[table]
    style=WEIGHTS[weight]
    name="ProximaKR-"+style
    # Retain the original copyright, designer, credit and license records.
    records={1:"Proxima KR",2:style,3:name+"-1",4:"Proxima KR "+style,6:name,
             16:"Proxima KR",17:style}
    nt=font['name']
    nt.names=[r for r in nt.names if r.nameID not in records]
    for key,value in records.items(): nt.setName(value,key,3,1,0x409)
    dest=FONTS/(name+".ttf")
    font.save(dest)
    check=TTFont(dest)
    cmap=check.getBestCmap()
    assert not wanted.difference(cmap)
    assert all(cp in cmap for cp in range(0xac00,0xd7a4))
    assert 'fvar' not in check and check['OS/2'].usWeightClass==weight
    return name,len(cmap),dest.stat().st_size

if __name__=="__main__":
    with ProcessPoolExecutor(max_workers=3) as pool:
        for result in pool.map(generate,WEIGHTS):
            print(*result,flush=True)
