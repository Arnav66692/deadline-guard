import sys
from PIL import Image
rows=[l.split('\t') for l in open(sys.argv[1]).read().splitlines()]
t0=float(rows[0][0])
def cls(px):
    r,g,b=px[:3]
    if b>200 and r<140 and g>140: return 'blue'
    if g>180 and r<120 and b<180: return 'green'
    if r>200 and g<120: return 'red'
    return 'other'
def region(im,box):
    c={}
    for x in range(box[0],box[2],2):
        for y in range(box[1],box[3],2):
            k=cls(im.getpixel((x,y))); c[k]=c.get(k,0)+1
    c.pop('other',None)
    return max(c,key=c.get) if c else 'none'
prev={}
for i,(ts,p) in enumerate(rows):
    im=Image.open(p).convert('RGB')
    s={'state':region(im,(37,438,130,466)),'verdict':region(im,(48,710,100,732)),'aipill':region(im,(1488,20,1500,30))}
    for k,v in s.items():
        if prev.get(k)!=v: print("raw %.3f trimmed %.3f frame %d %s=%s"%(float(ts)-t0,float(ts)-t0-1.5,i,k,v))
    prev=s
