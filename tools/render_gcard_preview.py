from PIL import Image, ImageDraw, ImageFont

REG="/tmp/msyh.ttf"; BOLD="/tmp/msyhbd.ttf"
BAHN="/mnt/d/Users/Seahi/Desktop/项目文档/下一代开源硬件/90_临时/bahnschrift_light.ttf"
def f(sz, b=False): return ImageFont.truetype(BOLD if b else REG, sz)
def fb(sz): return ImageFont.truetype(BAHN, sz)
F16=f(16); F18=f(18,True); F14=f(14); F13=f(13); F15=f(15); FB25=f(25,True); F20=f(20,True)

NORMAL, WARN, FAULT, OFFLINE, PENDING, INIT, EMPTY = 0,1,2,3,4,5,6

def cols(st):
    c=dict(accent=0x1F8BFF,border=0x262B33,bg=0x08090B,name=0xFFFFFF,value=0xFFFFFF,status=0x1F8BFF,ch=0x9AA2AE,unit=0xC6CCD4,sub=0x8A929E)
    if st==WARN: c.update(accent=0xFFB020,border=0xFFB020,bg=0x0D0B05,name=0xFFD28A,value=0xFFB020,status=0xFFB020,unit=0xFFB020,sub=0xFFB020)
    if st==FAULT: c.update(accent=0xFF4D4F,border=0xFF4D4F,bg=0x0F0708,name=0xFFB7B8,value=0xFF5F61,status=0xFF5F61)
    if st==OFFLINE: c.update(accent=0x3A4049,border=0x22262D,bg=0x050607,name=0x7A828D,value=0x6D7580,status=0x9AA2AD,ch=0x6F7681,unit=0x5A626D,sub=0x68707B)
    if st==PENDING: c.update(border=0x2A3038,bg=0x07090C,status=0x4AA3FF)
    if st==INIT: c.update(accent=0x49505B,border=0x262B33,bg=0x07080A,name=0x98A0AC,status=0x8A929E)
    if st==EMPTY: c.update(border=0x343A43,bg=0x030405,name=0x6D7581,ch=0x7D8590)
    return c
def hx(v): return (v>>16)&255,(v>>8)&255,v&255

def card(d,x,y,c):
    kind,st=c['kind'],c['state']; cost=cols(st)
    d.rounded_rectangle([x,y,x+213,y+100], radius=12, fill=hx(cost['bg']), outline=hx(cost['border']), width=1)
    if st!=EMPTY:
        d.rounded_rectangle([x,y+7,x+4,y+93], radius=4, fill=hx(cost['accent']))
    d.text((x+17,y+7), c['ch'], font=F16, fill=hx(cost['ch']), anchor='lt')
    d.text((x+213-11,y+7), c['name'], font=F18, fill=hx(cost['name']), anchor='rt')
    if st==EMPTY:
        d.text((x+17,y+36), "＋ 插入模块", font=F18, fill=(0x7D,0xB4,0xFF), anchor='lt')
        d.text((x+17,y+79), "点击开始配对", font=F13, fill=(0x6C,0x74,0x80), anchor='lt')
        return
    if kind=='num1':
        bb=d.textbbox((0,0), c['value'], font=fb(50))
        w=bb[2]-bb[0]; h=bb[3]-bb[1]
        vx=x+107-8; vy=y+50+6
        d.text((vx,vy), c['value'], font=fb(50), fill=hx(cost['value']), anchor='mm')
        d.text((vx+w//2+3, vy+h//2-2), c['unit'], font=F14, fill=hx(cost['unit']), anchor='ls')
    elif kind=='multi':
        d.text((x+17,y+24), c['value'], font=fb(38), fill=hx(cost['value']), anchor='lt')
        bb=d.textbbox((x+17,y+24), c['value'], font=fb(38))
        d.text((bb[2]+3, bb[3]-3), c['unit'], font=F14, fill=hx(cost['unit']), anchor='ls')
        subs=c['subs']; ys=[54,68] if len(subs)>=2 else [62]
        for i,(lab,val,unit) in enumerate(subs[:2]):
            t=f"{lab} {val} {unit}".strip()
            d.text((x+213-11, y+ys[i]), t, font=F13, fill=hx(cost['sub']), anchor='rt')
    elif kind=='var':
        d.text((x+17,y+24), c['value'], font=fb(38), fill=hx(cost['value']), anchor='lt')
        bb=d.textbbox((x+17,y+24), c['value'], font=fb(38))
        d.text((bb[2]+3, bb[3]-3), c['unit'], font=F14, fill=hx(cost['unit']), anchor='ls')
        subs=c['subs']; ys=[54,68] if len(subs)>=2 else [62]
        for i,(lab,val,unit) in enumerate(subs[:2]):
            t=f"{lab} {val} {unit}".strip()
            d.text((x+213-11, y+ys[i]), t, font=F13, fill=hx(cost['sub']), anchor='rt')
    else: # state / switch
        stc={WARN:0xFFB020,FAULT:0xFF5F61,OFFLINE:0x6D7580}.get(st,0xFFFFFF)
        d.text((x+107,y+24), c['value'], font=FB25, fill=hx(stc), anchor='mt')
        if c.get('sub'): d.text((x+107,y+59), c['sub'], font=F13, fill=hx(cost['sub'] if st!=WARN else 0xFFB020), anchor='mt')
    sc=hx(cost['status'])
    if st in (OFFLINE,INIT): d.ellipse([x+17,y+87,x+24,y+94], outline=sc, width=1)
    else: d.ellipse([x+17,y+87,x+24,y+94], fill=sc)
    d.text((x+29,y+80), c['status'], font=F13, fill=sc, anchor='lt')
    if kind=='switch' and 'sw' in c:
        sw=c['sw']; on=(sw==1)
        if sw==2: dim=True
        else: dim=False
        fillc=(0x1F8BFF if on else 0x252B33)
        d.rounded_rectangle([x+159,y+66,x+202,y+91], radius=13, fill=hx(fillc) if not dim else (0x1a,0x1f,0x24))
        kx=x+159+(21 if on else 3); ky=y+69
        d.ellipse([kx,ky,kx+19,ky+19], fill=(255,255,255) if on else (0x9A,0x9A,0xAE) if not dim else (0x63,0x68,0x6f))
    elif c.get('right'):
        rc={'normal':0x5AA9FF,'warn':0xFFB020,'fault':0xFF5F61}.get('warn' if st==WARN else 'fault' if st==FAULT else 'normal',0x6F7782)
        if st not in (WARN,FAULT) and st not in (NORMAL,PENDING,INIT,EMPTY): rc=0x6F7782
        if st==PENDING: rc=0x4AA3FF
        d.text((x+213-11,y+80), c['right'], font=F13, fill=hx(rc), anchor='rt')
    return

PAGES=[
 [dict(kind='num1',state=NORMAL,ch='CH1',name='插件名',value='123.4',unit='单位',status='正常'),
  dict(kind='multi',state=NORMAL,ch='CH2',name='插件名',value='123.4',unit='单位',subs=[('次值1','12.3','单位')],status='正常'),
  dict(kind='multi',state=NORMAL,ch='CH3',name='插件名',value='123.4',unit='单位',subs=[('次值1','12.3','单位'),('次值2','45.6','单位')],status='正常'),
  dict(kind='state',state=NORMAL,ch='CH4',name='插件名',value='状态词',sub='可选副说明',status='正常'),
  dict(kind='switch',state=NORMAL,ch='CH5',name='插件名',value='已开启',sub='可选副读数',status='正常',sw=1),
  dict(kind='var',state=NORMAL,ch='CH6',name='插件名',value='1234',unit='单位',subs=[('参数1','值',''),('参数2','值','')],status='正常',right='控制 ›')],
 [dict(kind='num1',state=NORMAL,ch='CH1',name='插件名',value='123.4',unit='单位',status='正常'),
  dict(kind='num1',state=WARN,ch='CH2',name='插件名',value='999',unit='单位',status='告警',right='查看 ›'),
  dict(kind='num1',state=FAULT,ch='CH3',name='插件名',value='--',unit='单位',status='故障',right='查看 ›'),
  dict(kind='num1',state=OFFLINE,ch='CH4',name='插件名',value='--',unit='单位',status='离线',right='最后 10:32'),
  dict(kind='state',state=PENDING,ch='CH5',name='插件名',value='待配对',status='待配对',right='去配对 ›'),
  dict(kind='num1',state=EMPTY,ch='CH6',name='空槽位',status='')],
 [dict(kind='num1',state=NORMAL,ch='CH1',name='光照',value='320',unit='lx',status='正常'),
  dict(kind='num1',state=NORMAL,ch='CH2',name='气压',value='1012',unit='hPa',status='正常'),
  dict(kind='multi',state=NORMAL,ch='CH3',name='温湿度',value='25.6',unit='°C',subs=[('湿度','48.0','%')],status='正常'),
  dict(kind='multi',state=NORMAL,ch='CH4',name='空气质量',value='680',unit='ppm',subs=[('温度','24.8','°C'),('湿度','52','%')],status='正常'),
  dict(kind='num1',state=NORMAL,ch='CH5',name='超声波',value='1.25',unit='m',status='正常'),
  dict(kind='num1',state=WARN,ch='CH6',name='CO',value='35',unit='ppm',status='告警',right='查看 ›')],
 [dict(kind='state',state=NORMAL,ch='CH1',name='门磁',value='已关闭',sub='3 分钟前关闭',status='正常'),
  dict(kind='state',state=WARN,ch='CH2',name='水浸',value='检测到漏水',sub='请立即检查',status='告警',right='查看 ›'),
  dict(kind='state',state=NORMAL,ch='CH3',name='人体存在',value='有人',sub='持续 12 秒',status='正常'),
  dict(kind='state',state=NORMAL,ch='CH4',name='烟感',value='无烟雾',sub='自检正常',status='正常'),
  dict(kind='state',state=OFFLINE,ch='CH5',name='门磁',value='--',status='离线',right='最后 10:32'),
  dict(kind='num1',state=EMPTY,ch='CH6',name='空槽位',status='')],
 [dict(kind='switch',state=NORMAL,ch='CH1',name='继电器',value='已开启',sub='负载 12.6 W',status='正常',sw=1),
  dict(kind='switch',state=NORMAL,ch='CH2',name='电磁阀',value='已开启',status='正常',sw=1),
  dict(kind='switch',state=NORMAL,ch='CH3',name='照明灯',value='已关闭',status='正常',sw=0),
  dict(kind='switch',state=NORMAL,ch='CH4',name='蜂鸣器',value='已关闭',status='正常',sw=0),
  dict(kind='switch',state=OFFLINE,ch='CH5',name='继电器',value='--',status='离线',sw=2),
  dict(kind='num1',state=EMPTY,ch='CH6',name='空槽位',status='')],
 [dict(kind='var',state=NORMAL,ch='CH1',name='电机',value='1200',unit='RPM',subs=[('方向','正转',''),('占空','65','%')],status='正常',right='控制 ›'),
  dict(kind='var',state=NORMAL,ch='CH2',name='舵机',value='90',unit='°',subs=[('状态','已到位','')],status='正常',right='调节 ›'),
  dict(kind='var',state=NORMAL,ch='CH3',name='步进电机',value='1200',unit='步',subs=[('状态','运行中','')],status='正常',right='控制 ›'),
  dict(kind='var',state=NORMAL,ch='CH4',name='风扇',value='65',unit='%',subs=[('转速','1800','RPM')],status='正常',right='调节 ›'),
  dict(kind='state',state=FAULT,ch='CH5',name='电机',value='堵转',sub='过流 2.4 A',status='故障',right='查看 ›'),
  dict(kind='num1',state=EMPTY,ch='CH6',name='空槽位',status='')],
]

for i,pg in enumerate(PAGES):
    im=Image.new('RGB',(460,322),(0x05,0x06,0x07)); d=ImageDraw.Draw(im)
    for j,c in enumerate(pg):
        card(d, 12+(j%2)*222, (j//2)*109 if j<2 else (j//2)*109, c) if False else card(d, 12+(j%2)*222, (j//2)*109, c)
    im.save(f'/tmp/gc_page{i}.png')
# combined 2x3
im=Image.new('RGB',(2*460+8, 3*322+16),(0x11,0x14,0x18))
for i in range(6):
    p=Image.open(f'/tmp/gc_page{i}.png')
    im.paste(p,((i%2)*(460+8), (i//2)*(322+8)))
im.save('/tmp/gc_all.png'); print(im.size)
