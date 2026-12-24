from PIL import Image, ImageDraw, ImageFont
from pathlib import Path
for scale in (1,2):
    res=scale*2
    im=Image.new("RGB",(768*res,438*res),"#f3f4f5")
    d=ImageDraw.Draw(im)
    def points(coords):return tuple(int(x*res) for x in coords)
    def line(coords):d.line(points(coords),fill='#d83431',width=4*res)
    def text(x,y,s,size,ink,idx=1):
        f=ImageFont.truetype("/System/Library/Fonts/HelveticaNeue.ttc",res*size,index=idx)
        d.text(points((x,y)),s,font=f,fill=ink,anchor="mm")
    d.rectangle(points((0,0,768,119)),fill='#101319')
    for x in [262,276,290]:
        d.polygon(points((x,64,x+8,64,x+20,33,x+12,33)),fill='#ff453d')
    text(414,47,'Rack Live',43,'#ffffff')
    text(384,90,'Live mixing. VST3 hosting. Seamless audio routing.',16,'#d1d6db',10)
    d.rectangle(points((506,120,768,438)),fill='#e6e9ed')
    text(252,147,'INSTALL THE MIXER',13,'#404958')
    text(636,147,'OPTIONAL DRIVER',13,'#a1222b')
    line((215,224,289,224))
    line((270,205,289,224,270,243))
    text(252,352,'Drag Rack Live to Applications',19,'#17212a')
    text(252,383,'No driver needed for automatic app capture.',15,'#394657',0)
    text(636,352,'Rack Live Audio Loop',18,'#17212a')
    text(636,382,'For manual loopback, open the',14,'#394657',0)
    text(636,401,'package and restart your Mac.',14,'#394657',0)
    im.resize((768*scale,438*scale),Image.Resampling.LANCZOS).save(Path(__file__).with_name('install'+('' if scale==1 else '@2x')+'.png'))
