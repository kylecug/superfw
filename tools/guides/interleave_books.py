import re,json,os,sys
sys.path.insert(0,'D:/coding/superfw/tools/guides')
AUTO='auto/'; G='D:/tools/superfw-out/guide-final/'
CN='一二三四五六七八九十'
def cn(i): return CN[i-1] if i<=10 else ('十'+CN[i-11] if i<20 else '二十'+(CN[i-21] if i>20 else ''))
def fix(t):
    t=t.replace('\r\n','\n')
    t=re.sub(r'(?m)^(\s*\d+)）',r'\1)',t)
    t=re.sub(r'(?m)^[ \t]*(?:Image|File|图像|文件|图片)[:：].*?\.(?:gif|png|jpg)[ \t]*[|；][ \t]*(.*)$',r'\1',t)
    t=re.sub(r'(?m)^[*\s]+$','',t); t=re.sub(r'(?m)^\s*[#*]+\s*','',t).replace('**','')
    t=t.replace('|','；'); t=re.sub(r'\n{3,}','\n\n',t)
    return t.strip()
def clean_old(t):
    t=t.replace('\r\n','\n')
    t=re.sub(r'(?m)^标签：攻略\s*$','',t).replace('<!--','').replace('-->','')
    t=re.sub(r'(?m)^={10,}\s*$','',t)
    t=re.sub(r'(?m)^第 ?([0-9一二三四五六七八九十]{1,3}) ?[章部回节篇分幕话][ 　]*',r'\1、',t)      # demote old chapter headings to short titles
    return re.sub(r'\n{3,}','\n\n',t).strip()
def pages(d,sub='auto'):
    meta=json.load(open(AUTO+d+'/groups.json',encoding='utf-8')); out=[]
    for i,names in enumerate(meta,1):
        z=open(AUTO+d+'/zh/c%02d.txt'%i,encoding='utf-8').read().replace('\r\n','\n')
        lines=z.split('\n'); pos=[]; start=0
        for n in names:
            for j in range(start,len(lines)):
                if lines[j].strip()=='【%s】'%n: pos.append(j); start=j+1; break
            else: pos.append(None)
        if None in pos: print('WARN',d,i,'missing heading for',[n for n,p in zip(names,pos) if p is None])
        for k,n in enumerate(names):
            if pos[k] is None: out.append((n,'')); continue
            nxt=next((p for p in pos[k+1:] if p is not None),len(lines))
            out.append((n,'\n'.join(lines[pos[k]+1:nxt]).strip()))
    return out
def episodes(d):
    eps={}; order=[]
    for n,t in pages(d):
        key=n.split('/')[0] if n.startswith('Episode') else 'intro'
        if key not in eps: eps[key]=[]; order.append(key)
        sub=n.split('/',1)[1] if '/' in n else n
        eps[key].append((sub,t))
    return order,eps
def split_old(lines,starts):
    idx=[i for i,l in enumerate(lines) if starts(l)]
    return [(lines[a],'\n'.join(lines[a:b])) for a,b in zip(idx,idx[1:]+[len(lines)])]
def build_pw(d,out,title,sources,note,names,old_sections,extra=None):
    order,eps=episodes(d)
    o=[title,'','来源（个人离线阅读，英文翻译为中文；每话后面附同一话的中文版旧整理，方便对照）：']+sources+['','说明：'+note,'']
    ch=1
    o+=['第%s章　游戏简介与操作'%cn(ch),'']; ch+=1
    for n,t in eps['intro']: o+=['【%s】'%n,fix(t),'']
    for k,key in enumerate([x for x in order if x!='intro']):
        en=key.split(':',1)[1].strip()
        o+=['第%s章　第%s话　%s（%s）'%(cn(ch),cn(k+1),names[k],en),'']; ch+=1
        for n,t in eps[key]: o+=['【%s】'%n,fix(t),'']
        if k<len(old_sections) and old_sections[k]:
            o+=['【中文版对照：第%s话 %s（旧版整理）】'%(cn(k+1),names[k]),'',clean_old(old_sections[k]),'']
        else:
            o+=['【中文版对照】','','（旧版中文攻略没有这一话。）','']
        if extra and k in extra: o+=['【另一来源（游民星空）】','',clean_old(extra[k]),'']
    s='\n'.join(o).rstrip()+'\n'; open(G+out,'w',encoding='utf-8',newline='\n').write(s)
    print(out,len(s.encode()),'chapters',ch-1)
# ---------- Phoenix Wright
def old_lines(f): return open(G+f,encoding='utf-8').read().replace('\r\n','\n').split('\n')
L=old_lines('逆转裁判1.txt')
end1=next(i for i,l in enumerate(L) if l.startswith('标签：攻略'))
secs=split_old(L[:end1],lambda l:re.match(r'^第[一二三四]话',l))
extra_pw2='\n'.join(L[next(i for i,l in enumerate(L) if '9718' in l)+2:])
build_pw('pw1','逆转裁判1_合并.txt','逆转裁判 1（Phoenix Wright: Ace Attorney）攻略',['https://strategywiki.org/ （英文，翻译为中文）','https://www.gamersky.com/handbook/200501/10234.shtml （中文版，旧版整理）'],
 '英文版用 Phoenix Wright（成步堂龙一）等英文人名，中文版人名见每话后面的对照。第五话是 DS 版新增，旧版中文没有。',
 ['最初的逆转','逆转姐妹','逆转的武士（逆转のトノサマン）','逆转、然后再见','再起的逆转'],[s for _,s in secs])
L=old_lines('逆转裁判2.txt'); secs=split_old(L,lambda l:re.match(r'^第[一二三四]章　',l))
build_pw('pw2','逆转裁判2_合并.txt','逆转裁判 2（Phoenix Wright: Justice For All）攻略',['https://strategywiki.org/ （英文，翻译为中文）','https://www.bilibili.com/read/cv29088527/ （中文版，旧版整理）'],
 '英文版人名与中文版不同，每话后面附中文版对照。',['失去的逆转','重逢然后逆转','逆转马戏团','再会了逆转'],[s for _,s in secs],extra={0:extra_pw2})
L=old_lines('逆转裁判3.txt'); secs=split_old(L,lambda l:re.match(r'^第[1-5]章　',l))
build_pw('pw3','逆转裁判3_合并.txt','逆转裁判 3（Phoenix Wright: Trials and Tribulations）攻略',['https://strategywiki.org/ （英文，翻译为中文）','https://www.bilibili.com/read/cv14576029/ （中文版，旧版整理）'],
 '英文版人名与中文版不同，每话后面附中文版对照。',['回忆的逆转','失窃的逆转','逆转的食谱','最初的逆转','华丽的逆转'],[s for _,s in secs])
# ---------- chapter-file books (Mother 3, Golden Sun 1/2): old Chinese sections inserted after the matching new chapter
def build_files(out,title,sources,note,chapters,inserts):
    o=[title,'','来源（个人离线阅读，英文翻译为中文；对应的中文旧版整理穿插在相应章节后面，方便对照）：']+sources+['','说明：'+note,'']
    n=0
    for i,(t,path) in enumerate(chapters):
        n+=1; o+=['第%s章　%s'%(cn(n),t),'',fix(open(path,encoding='utf-8').read()),'']
        for label,txt in inserts.get(i,[]):
            o+=['【中文版对照：%s（旧版整理）】'%label,'',clean_old(txt),'']
    s='\n'.join(o).rstrip()+'\n'; open(G+out,'w',encoding='utf-8',newline='\n').write(s)
    print(out,len(s.encode()),'chapters',n)
def sec_by(lines,starts):
    idx=[i for i,l in enumerate(lines) if starts(l)]
    return '\n'.join(lines[:idx[0]]),[('\n'.join(lines[a:b])) for a,b in zip(idx,idx[1:]+[len(lines)])]
# Mother 3
L=old_lines('地球冒险3.txt'); pre,sx=sec_by(L,lambda l:re.match(r'^第[一二三四五六七八]章 ',l))
pre='\n'.join(l for l in pre.split('\n') if not l.startswith('来源：主机友'))
m3=[('序章与操作','m3/zh/c01_pro.txt'),('游戏第一章：葬礼之夜（Night of the Funeral）','m3/zh/c02_ch1.txt'),('游戏第二章：盗贼冒险（Thief Adventure）','m3/zh/c03_ch2.txt'),
('游戏第三章：可疑的小贩（The Suspicious Peddler）','m3/zh/c04_ch3.txt'),('游戏第四章：Club Titiboo','m3/zh/c05_ch4.txt'),('游戏第五章：雷电之塔（Tower of Thunder）','m3/zh/c06_ch5.txt'),
('游戏第六、七章：向日葵田与七根针','m3/zh/c07_ch67.txt'),('游戏第八章：一切……（All Things...）','m3/zh/c08_ch8.txt'),('角色：Lucas、Kumatora、Flint','m3/zh/c09_chars.txt'),('武器、防具、食物与道具一览','m3/zh/c10_items.txt')]
build_files('地球冒险3_合并.txt','地球冒险 3（Mother 3）攻略',['https://strategywiki.org/wiki/Mother_3 （英文，翻译为中文）','https://www.zhujiyou.com/gba/gl/202007/4896_2.html （中文，旧版整理）'],
 '人名、道具名、PSI 技能名保留英文；每章后面附中文版同一章的剧情流程（含日文原名和中文译名）。',m3,
 {0:[('初期设定与序章',pre)],1:[('第一章 吊唁之夜',sx[0])],2:[('第二章 小偷的冒险',sx[1])],3:[('第三章 奇怪的旅行商人',sx[2])],4:[('第四章 Club Titiboo',sx[3])],5:[('第五章 雷之塔',sx[4])],6:[('第六章 向日葵高原与第七章 七根针','\n'.join(sx[5:7]))],7:[('第八章 一切，一切',sx[7])]})
# Golden Sun 2
L=old_lines('黄金太阳2失落的时代.txt'); pre,sx=sec_by(L,lambda l:re.match(r'^第[一二三四五六七八九十]章　',l))
pre='\n'.join(l for l in pre.split('\n') if l.strip() and not re.match(r'^(目录|　\d+\.)',l))
gs2=[('操作与新游戏','gs2/zh/c01_sys.txt'),('序章：Venus Lighthouse、Suhulla Gate、Idejima、Daila 与 Kandorean Temple','gs2/zh/c02_pro.txt'),
('Shrine of the Sea God、Dehkan Plateau、Indra Cavern、Madra 与 Mikasalla','gs2/zh/c03_sea.txt'),("Air's Rock、Garoh、Yampi Desert、Alhafra、Naribwe、Kibombo 与 Gabomba Statue",'gs2/zh/c04_air.txt'),
('Madra 再访、Lemurian Ship、Gabomba Catacombs、Yallam、Taopo Swamp、Aqua Rock 与 Tundaria Tower','gs2/zh/c05_lem.txt'),('Izumo、Gaia Rock、Champa、Ankohl Ruins、Sea of Time、Lemuria 与 Trial Road','gs2/zh/c06_izu.txt'),
('Atteka Inlet、Contigo、Jupiter Lighthouse、Magma Rock、Loho、Prox 与 Mars Lighthouse','gs2/zh/c07_end.txt'),('支线：Anemos Inner Sanctum、Sea of Time Islet Cave、Treasure Isle、Yampi Desert Cave','gs2/zh/c08_side.txt'),
('装备一览','gs2/zh/c09_equip.txt'),('Djinn 一览','gs2/zh/c10_djinn.txt'),('召唤一览','gs2/zh/c11_summ.txt'),('道具一览','gs2/zh/c12_items.txt')]
lab=['开始游戏时的注意事项','寻找船只：穿越因德拉','寻找船只：探索奥塞尼亚','寻找船只：南冈多瓦','东海：前期事务','东海：推进流程','进入时之海','西海：赫斯珀利亚与木星灯塔','西海：普罗克斯与火星灯塔','超高难度内容与结局']
ins={0:[(lab[0],pre+'\n\n'+sx[0])],2:[(lab[1],sx[1]),(lab[2],sx[2])],3:[(lab[3],sx[3])],4:[(lab[4],sx[4]),(lab[5],sx[5])],5:[(lab[6],sx[6])],6:[(lab[7],sx[7]),(lab[8],sx[8]),(lab[9],sx[9])]}
build_files('黄金太阳2_合并.txt','黄金太阳 2 失落的时代（Golden Sun: The Lost Age）攻略',['https://strategywiki.org/wiki/Golden_Sun:_The_Lost_Age （英文，翻译为中文）','https://goldensunwiki.net/wiki/Golden_Sun:_The_Lost_Age/Condensed_Walkthrough （英文，旧版整理的精简流程，CC BY-SA 4.0，中文译名）'],
 '人名、地名等保留英文；每个地区章节后面附旧版精简流程中对应的部分（用中文译名，括号内有英文，可以对照）。',gs2,ins)
# Golden Sun 1
old=open('D:/tools/superfw-out/guide-final/黄金太阳1_旧版游民星空.txt',encoding='utf-8').read().replace('\r\n','\n')
parts=re.split(r'(?m)^={10,}\n来源：(\S+)\n={10,}\n',old)
gs1=[('游戏系统与登场人物','gs1/zh/c01_sys.txt'),('Vale、Sol Sanctum 与 Vault','gs1/zh/c02_vale.txt'),('Goma Cave、Bilibin、Kolima 与 Bilibin Cave','gs1/zh/c03_goma.txt'),
('Imil、Mercury Lighthouse、Fuchin Temple、Mogall Forest 与 Xian','gs1/zh/c04_imil.txt'),('Alpine Crossing、Altin、Lama Temple、Lamakan Desert 与 Kalay','gs1/zh/c05_altin.txt'),
('Tolbi、Altmiller Cave 与 Colosso Tournament','gs1/zh/c06_tolbi.txt'),('Gondowan Passage、Suhalla 与 Lalivero','gs1/zh/c07_gond.txt'),('Babi Lighthouse 与 Venus Lighthouse','gs1/zh/c08_venus.txt'),
('隐藏区域：Lunpa 与 Crossbone Isle','gs1/zh/c09_opt.txt'),('装备一览','gs1/zh/c10_equip.txt'),('Djinn 一览','gs1/zh/c11_djinn.txt'),('召唤一览','gs1/zh/c12_summ.txt'),('道具一览','gs1/zh/c13_items.txt')]
build_files('黄金太阳1_合并.txt','黄金太阳 1（Golden Sun）攻略',['https://strategywiki.org/wiki/Golden_Sun （英文，翻译为中文）','https://www.gamersky.com/handbook/200509/16754.shtml 与 https://www.gamersky.com/handbook/200408/8303.shtml （中文，旧版整理的剧情流程）'],
 '人名、地名等保留英文；旧版中文只有剧情概要和每层迷宫的要点，没法逐地点对应，所以放在第一章后面整体对照阅读。',gs1,
 {0:[('剧情流程（游民星空）',parts[2]),('流程要点（游民星空，人名为日文）',parts[4])]})
