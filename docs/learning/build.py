import ast, html, json, pathlib, re, subprocess, hashlib, os, sys
from source_audit import ROOT, OUT
from notes import build_notes, note_href
H=html.escape
LEGACY=[
 ("1.1","收发与归属",ROOT/"docs/learning/packet-path/software-packet-learning.html"),
 ("1.2","报文解析",ROOT/"docs/learning/packet-parse/packet-parse-learning.html"),
 ("1.3","软件规则",ROOT/"docs/learning/software-rules/software-rules-learning.html")]
chapters=json.loads((OUT/"chapters.json").read_text(encoding="utf-8"))
progress=json.loads((OUT/"progress.json").read_text(encoding="utf-8"))
files=set(); evidence=[]
def fname(file): return file.replace("/","__")+".html"
def rel(path,base): return os.path.relpath(path,base).replace("\\","/")
def function(file,fn):
    text=(ROOT/file).read_text(encoding="utf-8")
    if file.endswith(".py"):
        nodes = ast.parse(text, filename=file).body
        owner, _, name = fn.rpartition(".")
        if owner:
            nodes = next((node.body for node in nodes if isinstance(node, ast.ClassDef) and node.name == owner), [])
        for node in nodes:
            if isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef)) and node.name == name:
                lines=text.splitlines(keepends=True)
                start=sum(len(line) for line in lines[:node.lineno - 1])
                end=sum(len(line) for line in lines[:node.end_lineno])
                return text,start,end
        raise ValueError((file,fn,"definition missing"))
    m=re.search(r"(?m)^[A-Za-z_][^\n;{}]*\b"+re.escape(fn)+r"\s*\([^;{}]*\)\s*\{",text)
    if not m: raise ValueError((file,fn,"definition missing"))
    end=text.find("\n}",m.start())+2
    assert end>m.end(),(file,fn)
    return text,m.start(),end
def ref(file,fn,anchor=None,n=None):
    text,start,end=function(file,fn)
    if anchor is not None and anchor not in text[start:end]: raise ValueError((file,fn,anchor,"anchor missing"))
    pos=start if anchor is None else text.index(anchor,start,end)
    start=text.rfind("\n",0,pos)+1
    if n: end=min(end,start+sum(len(x) for x in text[start:].splitlines(keepends=True)[:n]))
    line=text.count("\n",0,start)+1
    code=text[start:end].rstrip()
    # Never end a displayed excerpt in the next explanatory comment
    if code.count('/*')>code.count('*/'): code=code[:code.rfind('/*')].rstrip()
    while re.search(r'/\*[^*]*(?:\*(?!/)[^*]*)*\*/\s*$',code):
        code=re.sub(r'/\*[^*]*(?:\*(?!/)[^*]*)*\*/\s*$','',code).rstrip()
    files.add(file)
    r={"file":file,"fn":fn,"line":line,"endLine":line+len(code.splitlines())-1,
       "code":code,"sourceHref":"sources/"+fname(file)+"#L"+str(line)}
    return r
def step(s):
    r=ref(s["file"],s["fn"],s.get("anchor"),s.get("n"))
    related=[ref(*item) for item in s.get('related',[])]
    result={**s,**r,'related':related}; evidence.append(r); evidence.extend(related)
    return result
allpages=LEGACY+[(c["id"],c["title"],OUT/("section-"+c["id"]+".html")) for c in chapters]+[("3.1","程序从启动到退出",OUT/"startup/index.html")]
def nav(base,current):
    links=['<a href="'+H(rel(OUT/"index.html",base))+'">学习目录</a>']
    for id,title,path in allpages:
        links.append('<a '+('aria-current="page" ' if current==id else '')+'href="'+H(rel(path,base))+'">'+H(id+" "+title)+'</a>')
    return '<nav id="stage-nav" class="stage-nav" aria-label="完整章节导航">'+" · ".join(links)+'</nav>'
def insert_nav(text,base,current):
    text=re.sub(r'<nav id="stage-nav"[\s\S]*?</nav>\s*',"",text)
    return text.replace("</header>","</header>\n"+nav(base,current),1)
style=re.search(r"<style>([\s\S]*?)</style>",LEGACY[0][2].read_text(encoding="utf-8")).group(1)
extra=".stage-nav{display:flex;flex-wrap:wrap;gap:5px 12px;margin:14px 0;font-size:13px}.stage-nav a[aria-current=page]{font-weight:bold}.source-review{font-size:13px;margin:7px 0;overflow-wrap:anywhere}"
# Match legacy descriptions to real definitions; avoid manually maintaining line numbers
W="lib/dataplane/worker.c"; P="lib/dataplane/pipeline.c"; M="lib/dataplane/packet_mbuf.c"; PK="lib/dataplane/packet.c"; S="lib/dataplane/software_backend.c"
legacy_refs=[
 [[(W,"process_ingress")],[(W,"process_batch"),(M,"dppd_packet_parse_mbuf"),(W,"routed_decide"),(P,"dppd_pipeline_decide_counted")],[(W,"process_batch")],[(W,"flush_egress","uint16_t sent =",1)],[(W,"flush_egress","free_packets(packets + sent",1)]],
 [[(W,"process_batch","int parsed =",1),(M,"dppd_packet_parse_mbuf")],[(M,"dppd_packet_parse_mbuf"),(PK,"dppd_packet_parse_buffer"),(PK,"dppd_packet_parse_headers")],[(PK,"dppd_packet_parse_headers","ether_type = read_be16",1)],[(PK,"dppd_packet_parse_headers","if (ether_type != DPPD_ETHER_TYPE_IPV4)",1)],[(PK,"dppd_packet_parse_headers","packet->l4_type = DPPD_L4_UDP",1)],[(PK,"dppd_packet_parse_buffer"),(M,"dppd_packet_parse_mbuf"),(W,"process_batch","int parsed =",1),(W,"routed_decide")]],
 [[(W,"process_batch","routed_decide(runtime, ingress",1),(W,"routed_decide"),(P,"dppd_pipeline_decide_counted")],[(P,"dppd_pipeline_decide_counted","memset(decision",1)],[(S,"dppd_software_backend_decide_counted"),("lib/dataplane/acl.c","dppd_acl_classify"),("lib/dataplane/exact.c","dppd_exact_classify")],[(S,"dppd_software_backend_decide_counted","if (exact_tag != 0",5),(S,"rule_before")],[(S,"dppd_software_backend_decide_counted","if (selected != NULL)",24),(S,"count_packet"),(W,"process_batch","dppd_software_count_batch_flush",1)],[(P,"dppd_pipeline_decide_counted","if (software_decision.drop)",6),(W,"process_batch","if (decision.action != DPPD_PACKET_FORWARD)",1)]]
]
def legacy_script(refs,page):
    data=[]
    for row in refs:
        data.append([{"href":rel(OUT/r["sourceHref"].split("#")[0],page.parent)+"#L"+str(r["line"]),"label":r["file"]+" · "+r["fn"]+" · L"+str(r["line"])} for r in row])
    return """<script id="review-source-script">
(()=>{const refs=DATA;const loc=document.getElementById('detail-location');const box=document.createElement('div');box.className='source-review';box.id='review-sources';loc.after(box);
function sync(){const b=document.querySelector('[data-step][aria-current=step]');const i=b?Number(b.dataset.step):0;box.replaceChildren();for(const r of refs[i]){const a=document.createElement('a');a.href=r.href;a.textContent=r.label;a.target='_blank';a.rel='noopener';box.append(a,document.createElement('br'));}}
new MutationObserver(sync).observe(loc,{childList:true,characterData:true,subtree:true});sync();})();
</script>""".replace("DATA",json.dumps(data,ensure_ascii=False))
for k,(id,title,page) in enumerate(LEGACY):
    refs=[[ref(*item) for item in row] for row in legacy_refs[k]]
    evidence.extend(r for row in refs for r in row)
    if k:
        name="lesson" if k==1 else "section"
        datafile=page.parent/(name+".json")
        raw=datafile.read_text(encoding="utf-8")
        try: items=json.loads(raw)
        except json.JSONDecodeError:
            # Repair the existing literal newline inside one location string only
            raw=raw.replace("·\n dppd_packet_parse_headers","· dppd_packet_parse_headers")
            items=json.loads(raw)
        for item,row in zip(items,refs):
            item["location"]=" → ".join(r["file"]+":"+str(r["line"])+" · "+r["fn"] for r in row)
        datafile.write_text(json.dumps(items,ensure_ascii=False,indent=2)+"\n",encoding="utf-8")
        templatefile=page.parent/(name+"-template.html")
    else: templatefile=page
    text=templatefile.read_text(encoding="utf-8")
    text=insert_nav(text,page.parent,id)
    text=text.replace("｜后续：1.4 出口选择",'｜<a href="'+rel(OUT/"section-1.4.html",page.parent)+'">继续 1.4 出口选择与 ND</a>')
    text=re.sub(r'<script id="review-source-script">[\s\S]*?</script>',"",text)
    if "/* stage-review-style */" not in text:
        text=text.replace("</style>","/* stage-review-style */\n"+extra+"\n</style>",1)
    text=text.replace("</body>",legacy_script(refs,page)+"</body>")
    if k==0:
        # Replace all five location literals while preserving user-authored explanations and sent controls
        matches=list(re.finditer(r"location:'[^']*'",text))
        if not matches: matches=list(re.finditer(r'location:"[^"\n]*"',text))
        assert len(matches)==5
        for m,row in reversed(list(zip(matches,refs))):
            text=text[:m.start()]+"location:"+json.dumps(" → ".join(r["file"]+":"+str(r["line"])+" · "+r["fn"] for r in row),ensure_ascii=False)+text[m.end():]
        text=text.replace("return match ? Number(match[1]) - 1 : 3;","return match ? Number(match[1]) - 1 : 0;")
    if k==2 and 'id="review-next-section"' not in text:
        link='<p><a id="review-next-section" href="'+rel(OUT/"section-1.4.html",page.parent)+'">下一节 · 1.4 出口选择与 ND →</a></p>'
        text=text.replace("</article>",link+"</article>")
    templatefile.write_text(text,encoding="utf-8")
    if k: subprocess.run([sys.executable,str(page.parent/("build-"+name+".py"))],check=True,cwd=ROOT)
template=(OUT/"chapter-template.html").read_text(encoding="utf-8")
for i,c in enumerate(chapters):
    c["steps"]=[step(s) for s in c["steps"]]
    idx=i+3
    prev=allpages[idx-1]; nxt=allpages[idx+1] if idx+1<len(allpages) else None
    replacements={
    "TITLE":H(c["id"]+" "+c["title"]),"CHAPTER":"第 "+c["id"][0]+" 章 · "+("报文处理主线" if c["id"].startswith("1") else "规则管理主线"),
    "STYLE":style,"NAV":nav(OUT,c["id"]),"STATUS":H(progress["sections"][c["id"]]["status"]),"SCOPE":H(c["scope"]),
    "EXAMPLE":H(c["example"]),"FLOW":H(c["flow"]),"STEPS":json.dumps(c["steps"],ensure_ascii=False).replace("</",r"<\/"),
    "PREVIOUS":'<a href="'+H(rel(prev[2],OUT))+'">← '+H(prev[0]+" "+prev[1])+'</a>',
    "NEXT":'<a href="'+H(rel(nxt[2],OUT))+'">'+H(nxt[0]+" "+nxt[1])+' →</a>' if nxt else '<a href="index.html">返回目录与后续安排 →</a>'}
    text=(OUT/"install-template.html").read_text(encoding="utf-8") if c["id"]=="2.1" else template
    for key,value in replacements.items(): text=text.replace("__"+key+"__",value)
    (OUT/("section-"+c["id"]+".html")).write_text(text.rstrip()+"\n",encoding="utf-8")
# The startup guide keeps its plain-language overview visible; code is optional.
startup=json.loads((OUT/"startup/guide.json").read_text(encoding="utf-8"))
startup_sections=[]
startup_nav=[]
for number,s in enumerate(startup["steps"]):
    source=ref(**s["code"])
    related=[ref(*item) for item in s.get("related",[])]
    evidence.extend([source,*related])
    blocks=[]
    for item in [source,*related]:
        blocks.append('<div class="code-block"><p class="source"><a href="../'+H(item["sourceHref"])+'">'+H(item["file"])+':'+str(item["line"])+" · "+H(item["fn"])+'</a></p><pre><code>'+H(item["code"])+"</code></pre></div>")
    extra_links='<p class="source"><a href="../../../scripts/bind_nic.sh">scripts/bind_nic.sh</a> · <a href="../../../scripts/run_platform.sh">scripts/run_platform.sh</a></p>' if number==0 else ''
    startup_nav.append('<a href="#'+H(s["id"])+'">'+str(number)+" · "+H(s["title"])+"</a>")
    startup_sections.append('<article class="card step-card" id="'+H(s["id"])+'"><div class="stage-label">阶段 '+str(number)+'</div><h2>'+H(s["title"])+'</h2><p class="question">'+H(s["question"])+'</p><p>'+H(s["plain"])+'</p><pre>'+H(s["flow"])+'</pre><div class="result"><strong>走到这里：</strong>'+H(s["result"])+'</div><div class="boundary">'+H(s["boundary"])+extra_links+'</div><p class="handoff"><strong>怎么接下一步：</strong>'+H(s["next"])+'</p><details class="source-detail"><summary>源码对照（可选展开）</summary><p class="source-note">'+H(s["code_note"])+"</p>"+''.join(blocks)+'</details><a class="back-top" href="#overview">回到全景 ↑</a></article>')
startup_html=(OUT/"startup/template.html").read_text(encoding="utf-8").replace("__STAGE_NAV__",''.join(startup_nav)).replace("__STAGES__",''.join(startup_sections))
(OUT/"startup/index.html").write_text(startup_html.rstrip()+"\n",encoding="utf-8")

# Resolve progress links from the current source instead of storing line numbers.
current_ref=ref(progress["current"]["file"],progress["current"]["fn"])
next_ref=ref(progress["next"]["file"],progress["next"]["fn"])
caller_ref=ref(progress["next"]["file"],progress["next"]["caller_fn"],progress["next"]["caller_anchor"],1)
resume_href=note_href(progress["next"].get("href", caller_ref["sourceHref"]))
evidence.extend([current_ref,next_ref,caller_ref])
# Source links shared by the notes stay available after the current section changes.
files.update({
    "app/dppd-api/main.py",
    "app/dppd-flow-state/main.c",
    "app/dppctl/json.c",
    "app/dppctl/config_cli.c",
    "app/dppctl/conntrack_cli.c",
    "app/dppctl/transfer_cli.c",
    "app/dppd_monitor/main.c",
    "app/dppd_recovery/main.c",
    "app/dppd_scope/main.c",
    "include/dppd/capability.h",
    "include/dppd/flow_state.h",
    "include/dppd/management.h",
    "include/dppd/age.h",
    "include/dppd/packet.h",
    "include/dppd/recovery_guard.h",
    "include/dppd/runtime.h",
    "include/dppd/shared_count.h",
    "include/dppd/stats.h",
    "include/dppd/stats_values.h",
    "include/dppd/transfer.h",
    "lib/control/async_flow.c",
    "lib/control/age.c",
    "lib/control/cleanup_journal.c",
    "lib/control/flow_arp_codec.c",
    "lib/control/flow_request.c",
    "lib/control/flow_request_io.h",
    "lib/control/flow_service.c",
    "lib/control/flow_shared_count.c",
    "lib/control/flow_state.c",
    "lib/control/flow_store.c",
    "lib/control/monitor_channel.c",
    "lib/control/planner.c",
    "lib/control/recovery_cleanup.c",
    "lib/control/recovery_delete.c",
    "lib/control/recovery_guard.c",
    "lib/control/recovery_plan.c",
    "lib/control/recovery_scope.c",
    "lib/control/reset.c",
    "lib/control/transfer.c",
    "lib/dataplane/software_shared.c",
    "lib/dataplane/arp.c",
    "lib/dataplane/conntrack.c",
    "lib/dataplane/nd6.c",
    "lib/dataplane/tunnel.c",
    "lib/device/device.c",
    "lib/device/safety.c",
    "lib/device/topology.c",
    "lib/management/flow_management.c",
    "lib/management/server.c",
    "lib/observability/production.c",
    "lib/observability/stats.c",
    "lib/observability/telemetry.c",
    "lib/offload/async_flow.c",
    "lib/offload/capability.c",
    "lib/offload/compiled_flow.h",
    "lib/offload/rte_flow.c",
    "lib/offload/rte_flow_backend.c",
    "lib/offload/shared_count.c",
    "lib/runtime/config.c",
    "scripts/m3_hardware_peer.py",
    "scripts/m5_deploy.py",
    "scripts/m5_release.py",
    "scripts/verify_m3_hardware.py",
    "lib/runtime/device_recovery.c",
    "lib/runtime/managed.c",
    "lib/runtime/runtime.c",
    "tests/integration/managed_nd.py",
    "tests/integration/m5_northbound.py",
    "tests/integration/m5_release.py",
    "tests/integration/m5_requests.py",
    "tests/unit/test_flow_contract.c",
    "tests/unit/test_flow_configuration.c",
    "tests/unit/test_flow_management.c",
    "tests/unit/test_flow_request.c",
    "tests/unit/test_flow_shared_count.c",
    "tests/unit/test_northbound.py",
    "tests/unit/test_m5_release.py",
})
# Source copies allow actual line anchors to work in an ordinary local browser
(OUT/"sources").mkdir(exist_ok=True)
for file in sorted(files):
    text=(ROOT/file).read_text(encoding="utf-8")
    lines="".join('<div class="line" id="L'+str(i)+'"><a href="#L'+str(i)+'">'+str(i)+'</a><code>'+H(l)+'</code></div>' for i,l in enumerate(text.splitlines(),1))
    body='<!doctype html><html lang="zh-CN"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>'+H(file)+'</title><style>body{font:14px/1.7 Consolas,"Microsoft YaHei",monospace;margin:20px;color:#183047;background:#f7f9fc}.line{display:flex;gap:16px;scroll-margin-top:20px}.line a{min-width:4em;color:#526579;text-align:right}.line code{white-space:pre-wrap;overflow-wrap:anywhere}.line:target{background:#ffe3a4}header{position:sticky;top:0;padding:12px;background:#eef4fb}a{color:#215ba4}</style><header><a href="../index.html">学习目录</a> · '+H(file)+' · 当前源码副本，修改源码后需重新构建</header>'+lines+'</html>'
    (OUT/"sources"/fname(file)).write_text(body,encoding="utf-8")
build_notes(OUT, {(ROOT/file).resolve(): "sources/"+fname(file) for file in files})
# Directory keeps both complete chains visible without selecting a step
cards=""
note_cards=[("4.1","连接跟踪怎样认出 UDP 回包","conntrack.md#41-连接跟踪怎样认出-udp-回包"),
            ("4.2","TCP 首包与握手","conntrack.md#42-tcp-首包怎样建立候选会话"),
            ("4.3","TCP 会话如何结束","conntrack.md#43-tcp-会话如何结束"),
            ("4.4","SNAT 怎样建立映射","conntrack.md#44-snat-怎样建立映射"),
            ("4.5","SNAT 怎样改写报文","conntrack.md#45-snat-怎样改写报文"),
            ("4.6","DNAT 怎样把请求交给内网服务","conntrack.md#46-dnat-怎样把请求交给内网服务"),
            ("4.7","IPv6 NAT 怎样改写报文","conntrack.md#47-ipv6-nat-怎样改写报文"),
            ("4.8","怎样查询一条会话的 NAT 映射","conntrack.md#48-怎样查询一条会话的-nat-映射"),
            ("5.1","设备复位前怎样确认事件并停止收发","device-recovery.md#51-设备复位前怎样确认事件并停止收发"),
            ("5.2","为什么要在网口复位前清理旧对象","device-recovery.md#52-为什么要在网口复位前清理旧对象"),
            ("5.3","网口怎样停止、复位和重新配置","device-recovery.md#53-网口怎样停止复位和重新配置"),
            ("5.4","网口恢复后怎样重建硬件规则","device-recovery.md#54-网口恢复后怎样重建硬件规则"),
            ("5.5","worker 恢复后怎样发布 READY","device-recovery.md#55-worker-恢复后怎样发布-ready"),
            ("5.6","设备复位失败后怎样判断能否重试","device-recovery.md#56-设备复位失败后怎样判断能否重试"),
            ("6.1","项目规则怎样转成 DPDK 硬件规则","hardware-rules.md#61-项目规则怎样转成-dpdk-硬件规则"),
            ("6.2","网卡驱动怎样校验和创建规则","hardware-rules.md#62-网卡驱动怎样校验和创建规则"),
            ("6.3","怎样查询驱动支持情况","hardware-rules.md#63-怎样查询驱动支持情况"),
            ("6.4","硬件规则怎样绑定共享计数器","hardware-rules.md#64-硬件规则怎样绑定共享计数器"),
            ("6.5","共享计数器怎样查询和删除","hardware-rules.md#65-共享计数器怎样查询和删除"),
            ("6.6","异步创建怎样确认规则已安装","hardware-rules.md#66-异步创建怎样确认规则已安装"),
            ("6.7","异步创建失败后怎样清理","hardware-rules.md#67-异步创建失败后怎样清理"),
            ("6.8","异步更新怎样替换旧规则","hardware-rules.md#68-异步更新怎样替换旧规则"),
            ("7.1","一条 UDP 9000 规则怎样从命令走到网口","project-review.md#71-一条-udp-9000-规则怎样从命令走到网口"),
            ("8.1","缺少下一跳 MAC 时，业务包去哪了","ipv4-arp.md#81-缺少下一跳-mac-时业务包去哪了"),
            ("8.2","收到 ARP 应答后，等待包怎样继续","ipv4-arp.md#82-收到-arp-应答后等待包怎样继续"),
            ("8.3","一直收不到 ARP 应答时，等待包怎样释放","ipv4-arp.md#83-一直收不到-arp-应答时等待包怎样释放"),
            ("8.4","已有的 ARP MAC 过期后怎样刷新","ipv4-arp.md#84-已有的-arp-mac-过期后怎样刷新"),
            ("8.5","网口的本机 IPv4 地址怎样变为可用","ipv4-arp.md#85-网口的本机-ipv4-地址怎样变为可用"),
            ("8.6","地址冲突后怎样重新检测","ipv4-arp.md#86-地址冲突后怎样重新检测"),
            ("8.7","ARP 策略怎样写盘并随启动恢复","ipv4-arp.md#87-arp-策略怎样写盘并随启动恢复"),
            ("8.8","怎样分页查看 ARP 邻居","ipv4-arp.md#88-怎样分页查看-arp-邻居"),
            ("8.9","怎样判断 IPv4 卡在本机地址还是下一跳","ipv4-arp.md#89-怎样判断-ipv4-卡在本机地址还是下一跳"),
            ("9.1","stats 怎样按网口和队列汇总统计","stats.md#91-stats-怎样按网口和队列汇总统计"),
            ("9.2","管理命令和遥测各读哪份统计","stats.md#92-管理命令和遥测各读哪份统计"),
            ("9.3","并发读取统计时怎样理解采样时间","stats.md#93-并发读取统计时怎样理解采样时间"),
            ("9.4","怎样用周期统计日志算收发速率","stats.md#94-怎样用周期统计日志算收发速率"),
            ("9.5","怎样从遥测区分空闲和卡住的 worker","stats.md#95-怎样从遥测区分空闲和卡住的-worker"),
            ("9.6","worker 超时后，受管进程怎样退出","stats.md#96-worker-超时后受管进程怎样退出"),
            ("9.7","业务进程异常退出后，监护进程怎样决定是否重启","stats.md#97-业务进程异常退出后监护进程怎样决定是否重启"),
            ("9.8","恢复记录怎样决定业务是否可以重启","stats.md#98-恢复记录怎样决定业务是否可以重启"),
            ("9.9","清理中断后，进度日志怎样续上","stats.md#99-清理中断后进度日志怎样续上"),
            ("9.10","盘点结果怎样区分对象不存在和证据不足","stats.md#910-盘点结果怎样区分对象不存在和证据不足"),
            ("9.11","怎样从恢复日志定位清理停在哪一步","stats.md#911-怎样从恢复日志定位清理停在哪一步"),
            ("9.12","清理失败后，监护何时重试、何时停止","stats.md#912-清理失败后监护何时重试何时停止"),
            ("9.13","清理进程退出后，监护怎样释放租约","stats.md#913-清理进程退出后监护怎样释放租约"),
            ("9.14","拿到租约后，为什么删除前还要复核","stats.md#914-拿到租约后为什么删除前还要复核"),
            ("9.15","内核确认删除后，为什么还要重新盘点","stats.md#915-内核确认删除后为什么还要重新盘点"),
            ("9.16","全部清理完后，保护记录怎样放行业务重启","stats.md#916-全部清理完后保护记录怎样放行业务重启"),
            ("10.1","一个 VXLAN 报文怎样分开解析内外层","tunnel.md#101-一个-vxlan-报文怎样分开解析内外层"),
            ("10.2","隧道解析失败时，worker 怎样处理这个包","tunnel.md#102-隧道解析失败时worker-怎样处理这个包"),
            ("10.3","Geneve 怎样跳过可变选项并找到内层","tunnel.md#103-geneve-怎样跳过可变选项并找到内层"),
            ("10.4","GRE 怎样根据标志位算出内层偏移","tunnel.md#104-gre-怎样根据标志位算出内层偏移"),
            ("10.5","隧道统计怎样从 worker 走到查询结果","tunnel.md#105-隧道统计怎样从-worker-走到查询结果"),
            ("11.1","一条双向交换规则怎样展开成两条网卡规则","transfer.md#111-一条双向交换规则怎样展开成两条网卡规则"),
            ("11.2","三个网口为什么要在同一个交换域","transfer.md#112-三个网口为什么要在同一个交换域"),
            ("11.3","计划怎样检查冲突和版本","transfer.md#113-计划怎样检查冲突和版本"),
            ("11.4","双向规则怎样整批安装","transfer.md#114-双向规则怎样整批安装"),
            ("11.5","怎样用两条规则的 COUNT 验证转发方向","transfer.md#115-怎样用两条规则的-count-验证转发方向"),
            ("11.6","双向规则共用 COUNT 后，怎样读出合计","transfer.md#116-双向规则共用-count-后怎样读出合计"),
            ("11.7","两个方向怎样各自老化","transfer.md#117-两个方向怎样各自老化"),
            ("11.8","双向规则怎样按版本整批删除","transfer.md#118-双向规则怎样按版本整批删除"),
            ("11.9","程序重启后，共享计数器和规则怎样恢复","transfer.md#119-程序重启后共享计数器和规则怎样恢复"),
            ("11.10","恢复中途失败，怎样撤销已创建的对象","transfer.md#1110-恢复中途失败怎样撤销已创建的对象"),
            ("11.11","怎样区分规则命中、报文送达和绕过 worker","transfer.md#1111-怎样区分规则命中报文送达和绕过-worker"),
            ("12.1","同一个受管规则请求重试时，怎样避免重复安装","durable-request.md#121-同一个受管规则请求重试时怎样避免重复安装"),
            ("12.2","新请求怎样先写盘再执行","durable-request.md#122-新请求怎样先写盘再执行"),
            ("12.3","程序重启后怎样处理 PENDING 和 DONE 回执","durable-request.md#123-程序重启后怎样处理-pending-和-done-回执"),
            ("12.4","两次写盘之间崩溃，磁盘上会留下什么","durable-request.md#124-两次写盘之间崩溃磁盘上会留下什么"),
            ("12.5","客户端怎样根据回执决定是否重试","durable-request.md#125-客户端怎样根据回执决定是否重试"),
            ("12.6","HTTP 接口怎样复用持久请求","durable-request.md#126-http-接口怎样复用持久请求"),
            ("12.7","网关超时后，怎样确认原请求的结果","durable-request.md#127-网关超时后怎样确认原请求的结果"),
            ("12.8","回执过期后怎样核对现有规则","durable-request.md#128-回执过期后怎样核对现有规则"),
            ("12.9","写盘修复后怎样确认原请求的结果","durable-request.md#129-写盘修复后怎样确认原请求的结果"),
            ("12.10","模板和共享计数器怎样一起提交","durable-request.md#1210-模板和共享计数器怎样一起提交"),
            ("12.11","模板怎样拿到共享计数器的实际版本","durable-request.md#1211-模板怎样拿到共享计数器的实际版本"),
            ("12.12","批量配置失败后怎样确认哪些改动生效","durable-request.md#1212-批量配置失败后怎样确认哪些改动生效"),
            ("12.13","配置分页怎样保证读的是同一版本","durable-request.md#1213-配置分页怎样保证读的是同一版本"),
            ("12.14","删除模板和共享计数器前要检查哪些引用","durable-request.md#1214-删除模板和共享计数器前要检查哪些引用"),
            ("12.15","规则已经删除，为什么还要等 worker","durable-request.md#1215-规则已经删除为什么还要等-worker"),
            ("12.16","同一个计数器 ID 重建后，怎样识别旧版本","durable-request.md#1216-同一个计数器-id-重建后怎样识别旧版本"),
            ("13.1","健康检查怎样判断数据面已就绪","managed-health.md#131-健康检查怎样判断数据面已就绪"),
            ("13.2","怎样从健康响应看 worker 和网口链路","managed-health.md#132-怎样从健康响应看-worker-和网口链路"),
            ("13.3","地址还在检测时，为什么 worker 仍在运行","managed-health.md#133-地址还在检测时为什么-worker-仍在运行"),
            ("13.4","写盘异常时，健康检查怎样反映恢复过程","managed-health.md#134-写盘异常时健康检查怎样反映恢复过程"),
            ("13.5","审计日志写不出去，为什么健康查询还能响应","managed-health.md#135-审计日志写不出去为什么健康查询还能响应"),
            ("13.6","审计队列满了，哪些日志会被丢弃","managed-health.md#136-审计队列满了哪些日志会被丢弃"),
            ("13.7","并发请求多时，网关怎样限制连接和读取","managed-health.md#137-并发请求多时网关怎样限制连接和读取"),
            ("13.8","网关关停时，怎样收回连接和日志线程","managed-health.md#138-网关关停时怎样收回连接和日志线程"),
            ("13.9","网关怎样选择 Unix socket 或 TCP 监听","managed-health.md#139-网关怎样选择-unix-socket-或-tcp-监听"),
            ("13.10","TCP 监听怎样启用 TLS","managed-health.md#1310-tcp-监听怎样启用-tls"),
            ("13.11","凭据文件怎样加载和轮换","managed-health.md#1311-凭据文件怎样加载和轮换"),
            ("13.12","daemon 重启后，网关怎样重新查到原回执","managed-health.md#1312-daemon-重启后网关怎样重新查到原回执"),
            ("14.1","发布目录怎样让 daemon 和网关使用同一套程序","managed-release.md#141-发布目录怎样让-daemon-和网关使用同一套程序"),
            ("14.2","切换前怎样用候选版本检查现有配置","managed-release.md#142-切换前怎样用候选版本检查现有配置"),
            ("14.3","怎样确认停下的是本次部署管理的旧进程","managed-release.md#143-怎样确认停下的是本次部署管理的旧进程"),
            ("14.4","旧进程退出后，怎样确认管理 socket 可以清理","managed-release.md#144-旧进程退出后怎样确认管理-socket-可以清理"),
            ("14.5","候选进程怎样登记身份并通过就绪检查","managed-release.md#145-候选进程怎样登记身份并通过就绪检查")]
for id,title,href in [(id,title,rel(path,OUT)) for id,title,path in allpages]+note_cards:
    status=progress["sections"][id]
    cards+='<a class="card entry" href="'+H(note_href(href))+'"><h2>'+H(id+" "+title)+'</h2><p class="study-status">'+H(status["status"])+'</p><p>'+H(status["detail"])+'</p></a>'
material=progress.get("material_sync")
material_links=('''<details id="material-sync"><summary>最近补齐的讲解 · '''+H(material["updated_at"])+'''</summary><p>'''+H(material["description"])+'''</p><ul>'''+''.join('<li><a href="'+H(note_href(t["href"]))+'">'+H(t["title"])+'</a></li>' for t in material["topics"])+'''</ul></details>''') if material else ''
progress_panel='''<section class="card learning-progress" id="learning-progress" aria-labelledby="progress-title">
<div class="eyebrow">学习进度 · 更新于 <time id="progress-date" datetime="'''+H(progress["updated_at"])+'''">'''+H(progress["updated_at"])+'''</time></div>
<h2 id="progress-title">当前停在：'''+H(progress["current"]["title"])+'''</h2>
<p>'''+H(progress["summary"])+'''</p>
<div class="progress-grid"><div><h3>刚读到哪里</h3><p>'''+H(progress["current"]["description"])+'''</p>
<p><a id="review-learning" href="'''+H(note_href(progress["current"]["review_href"]))+'''">'''+H(progress["current"].get("review_label","回顾当前内容"))+'''</a> · <a href="'''+H(current_ref["sourceHref"])+'''">'''+H(current_ref["fn"])+''' 源码</a></p></div>
<div class="next-reading"><h3>下一步：'''+H(progress["next"]["title"])+'''</h3><p>'''+H(progress["next"]["description"])+'''</p>
<a class="resume-link" id="resume-learning" href="'''+H(resume_href)+'''">'''+H(progress["next"].get("link_label","继续学习"))+''' →</a>
<p class="progress-sources"><a href="'''+H(caller_ref["sourceHref"])+'''">'''+H(progress["next"].get("caller_label","查看调用位置"))+'''</a> · <a href="'''+H(next_ref["sourceHref"])+'''">'''+H(next_ref["fn"])+''' 源码</a></p></div></div>
<p class="progress-note">'''+H(progress["next"]["note"])+'''</p><details><summary>最近这轮走读的调用链</summary><pre>'''+H(progress["recent_flow"])+'''</pre></details>
'''+material_links+'''<p class="progress-note">'''+H(progress["basis"])+'''；页面点击只切换内容，进度由学习记录维护</p></section>'''
follow_up=''.join('<li><a href="'+H(note_href(s["href"]))+'">'+H(s["title"])+'</a>：'+H(s["detail"])+'</li>' for s in progress["follow_up"])
later='；'.join(H(s) for s in progress["later"])
index='''<!doctype html><html lang="zh-CN"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>DPDK 源码学习目录</title><style>'''+style+'''
.entries{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:14px;margin:20px 0}.entry{text-decoration:none}.entry p{font-size:13px;color:var(--muted)}.entry .study-status{font-weight:700;color:var(--blue)}.flows{display:grid;grid-template-columns:1fr 1fr;gap:14px}.learning-progress{margin:20px 0;border-top:4px solid var(--blue)}.learning-progress h2{font-size:22px}.learning-progress h3{font-size:16px;margin:0 0 10px}.progress-grid{display:grid;grid-template-columns:minmax(0,1fr) minmax(0,1fr);gap:24px;margin:20px 0}.next-reading{padding:18px;background:#eef4fb;border-radius:8px}.resume-link{display:inline-block;background:var(--blue);color:white;padding:10px 16px;border-radius:6px;text-decoration:none;font-weight:700}.progress-note,.progress-sources{font-size:13px;color:var(--muted)}.progress-sources a{overflow-wrap:anywhere}.learning-progress summary{cursor:pointer;color:var(--blue)}.learning-progress pre{white-space:pre-wrap;overflow-wrap:anywhere}.follow-up li{margin:10px 0}@media(max-width:800px){.entries,.flows,.progress-grid{grid-template-columns:1fr}main{padding:18px}} </style><main>
<header><div><div class="eyebrow">源码学习 · 当前阶段整理</div><h1>先看程序全貌，再读报文与规则</h1><p class="sub">先分清准备、运行和退出，再顺着调用关系读代码；材料已整理与个人已经掌握是两件事</p></div></header>
'''+progress_panel+'''
<section class="flows"><div class="card"><h2>第 1 章 · 报文处理</h2><pre>收包 → 逐包解析 → 软件规则匹配
  → 路由 / 端口配对 → 静态邻居 / ND
  → 改写 → 按出口收集 → TX / 释放</pre></div>
<div class="card"><h2>第 2 章 · 规则管理</h2><pre>控制请求 → prepare / commit → exact / ACL
  → 发布 active → service->rules → finalize → 保存入口
删除 / 回滚 → 新快照 → QSBR 回收旧表</pre></div></section>
<div class="clear">阅读方法：先看每节顶部固定示例与完整路径，再读当前代码、输入输出和状态变化。可用“展开本节全部步骤”连续阅读。源码链接打开带行号的本地副本，返回目录可跨节复习。</div>
<h2>各节学习进度</h2><section class="entries">'''+cards+'''</section>
<section class="card follow-up"><h2>接下来按这条线继续</h2><ol>'''+follow_up+'''</ol><p>以上内容串起来后，再选择深入：'''+later+'''。</p><p class="progress-note">读代码时补充过的基础知识：'''+H('、'.join(progress["language_topics"]))+'''</p></section>
<footer><a href="review.html">查看本次范围、源码验证、浏览器检查及待核实问题</a> · 本地教学页面，不运行 DPDK、不发送报文</footer></main></html>'''
(OUT/"index.html").write_text(index,encoding="utf-8")
manifest={"pages":[rel(p,OUT) for _,_,p in allpages],"steps":evidence,"source_files":sorted(files)}
(OUT/"manifest.json").write_text(json.dumps(manifest,ensure_ascii=False,indent=2),encoding="utf-8")
print("Built",len(allpages),"chapters;",sum(len(c["steps"]) for c in chapters),"new steps;",len(files),"source views")

