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
            owner_types = (ast.ClassDef, ast.FunctionDef, ast.AsyncFunctionDef)
            parent = next((node for node in nodes if isinstance(node, owner_types) and node.name == owner), None)
            nodes = ast.walk(parent) if parent is not None else ()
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
    "docs/learning/labs/burst_cost.c",
    "docs/learning/labs/run_burst.py",
    "docs/learning/labs/burst-results.csv",
    "docs/learning/labs/run_count.py",
    "docs/learning/labs/count_compat.h",
    "docs/learning/labs/count-results.txt",
    "docs/learning/labs/run_flow_query.py",
    "docs/learning/labs/run_packet_evidence.py",
    "docs/learning/labs/flow-query-results.txt",
    "docs/learning/labs/packet-evidence-results.txt",
    "docs/learning/labs/run_transfer.py",
    "docs/learning/labs/transfer_compat.h",
    "docs/learning/labs/transfer-results.txt",
    "docs/learning/labs/run_transfer_failures.py",
    "docs/learning/labs/transfer-failures-results.txt",
    "docs/learning/labs/run_recovery_replay.py",
    "docs/learning/labs/recovery_replay.c",
    "docs/learning/labs/recovery-replay-results.txt",
    "docs/learning/labs/run_startup_isolation.py",
    "docs/learning/labs/startup-isolation-results.txt",
    "tests/integration/m3_shared_recovery.py",
    "tests/integration/shared_recovery_faults.c",
    "tests/integration/health_readiness.py",
    "tests/unit/test_shared_recovery_backend.c",
    "lib/control/recovery_inspect.c",
    "docs/learning/labs/run_shared_recovery.py",
    "docs/learning/labs/shared_recovery.c",
    "docs/learning/labs/shared_guard_compat.h",
    "docs/learning/labs/shared-recovery-results.txt",
    "tests/unit/test_shared_recovery_journal.c",
    "docs/learning/labs/run_shared_retry.py",
    "docs/learning/labs/shared_retry.c",
    "docs/learning/labs/shared_retry_compat.h",
    "docs/learning/labs/shared-retry-results.txt",
    "docs/learning/labs/shared_faults.c",
    "docs/learning/labs/run_shared_faults.py",
    "docs/learning/labs/shared-faults-results.txt",
    "docs/learning/labs/udp_cli.py",
    "docs/learning/labs/udp_cli.c",
    "docs/learning/labs/udp_path.c",
    "docs/learning/labs/run_udp_path.py",
    "docs/learning/labs/udp-path-results.txt",
    "docs/learning/labs/count_error.c",
    "docs/learning/labs/run_count_error.py",
    "docs/learning/labs/count-error-results.txt",
    "docs/learning/labs/run_linux_debug.py",
    "docs/learning/labs/linux-debug-results.txt",
    "docs/learning/labs/memory_dma.c",
    "docs/learning/labs/run_memory_dma.py",
    "docs/learning/labs/memory-dma-results.txt",
    "docs/learning/labs/pmd_io.c",
    "docs/learning/labs/run_pmd_io.py",
    "docs/learning/labs/pmd-io-results.txt",
    "docs/learning/labs/multicore.c",
    "docs/learning/labs/run_multicore.py",
    "docs/learning/labs/multicore-results.txt",
    "docs/learning/labs/throughput.c",
    "docs/learning/labs/run_throughput.py",
    "docs/learning/labs/throughput-results.csv",
    "docs/learning/labs/throughput-results.txt",
    "docs/learning/labs/nic_proof.c",
    "docs/learning/labs/run_nic_proof.py",
    "docs/learning/labs/nic-proof-results.json",
    "docs/learning/labs/nic-proof-results.txt",
    "docs/learning/labs/rule-inspect-results.json",
    "docs/learning/labs/rule-inspect-results.txt",
    "app/dppctl/decimal.h",
    "tests/integration/rule_inspect.py",
    "tests/unit/test_dppctl.c",
    "tests/unit/test_packet.c",
    "tests/unit/test_rule_status.c",
    "lib/dataplane/ipv4_rewrite.c",
    "tests/integration/software_traffic.c",
    "tests/integration/rule_status.py",
    "meson.build",
    "tests/integration/flow_faults.c",
    "tests/integration/recovery_isolation.py",
    "include/dppd/control.h",
    "include/dppd/offload.h",
    "include/dppd/rte_flow_backend.h",
    "tests/unit/test_control.c",
    "tests/unit/test_m3_hardware.py",
    "tests/unit/test_transfer.c",
    "tests/unit/meson.build",
    "app/dppd-api/main.py",
    "app/dppd-flow-state/main.c",
    "app/dppctl/json.c",
    "app/dppctl/config_cli.c",
    "app/dppctl/conntrack_cli.c",
    "app/dppctl/transfer_cli.c",
    "app/dppd_monitor/main.c",
    "app/dppd_recovery/main.c",
    "app/dppd_scope/main.c",
    "include/dppd/admission.h",
    "include/dppd/capability.h",
    "include/dppd/config.h",
    "include/dppd/flow_state.h",
    "include/dppd/flow_template.h",
    "include/dppd/management.h",
    "include/dppd/numa.h",
    "include/dppd/age.h",
    "include/dppd/packet.h",
    "include/dppd/recovery_guard.h",
    "include/dppd/routing.h",
    "include/dppd/rule.h",
    "include/dppd/runtime.h",
    "include/dppd/shared_count.h",
    "include/dppd/software_backend.h",
    "include/dppd/stats.h",
    "include/dppd/stats_values.h",
    "include/dppd/transfer.h",
    "lib/control/async_flow.c",
    "lib/control/age.c",
    "lib/control/cleanup_journal.c",
    "lib/control/flow_arp_codec.c",
    "lib/control/flow_conntrack_codec.c",
    "lib/control/flow_nd6_codec.c",
    "lib/control/flow_request.c",
    "lib/control/flow_request_io.h",
    "lib/control/flow_routing_codec.c",
    "lib/control/flow_service.c",
    "lib/control/rule_repository.c",
    "lib/control/flow_shared_count.c",
    "lib/control/flow_state.c",
    "lib/control/flow_store.c",
    "lib/control/flow_template.c",
    "lib/control/monitor_channel.c",
    "lib/control/persistence.c",
    "lib/control/persistence_codec.h",
    "lib/control/planner.c",
    "lib/control/recovery_cleanup.c",
    "lib/control/recovery_delete.c",
    "lib/control/recovery_guard.c",
    "lib/control/recovery_plan.c",
    "lib/control/recovery_scope.c",
    "lib/control/reset.c",
    "lib/control/rule.c",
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
    "scripts/benchmark_m4.py",
    "scripts/verify_m3_hardware.py",
    "scripts/inspect_m3_environment.py",
    "scripts/verify_m4.py",
    "scripts/verify_m5.py",
    "scripts/verify_m5_production.py",
    "docs/m4_acceptance_contract.json",
    "lib/runtime/device_recovery.c",
    "lib/runtime/managed.c",
    "lib/runtime/numa.c",
    "lib/runtime/runtime.c",
    "tests/integration/rss_receive.c",
    "tests/integration/managed_nd.py",
    "tests/integration/m5_flow_restart.c",
    "tests/integration/m5_flow_restart.py",
    "lib/dataplane/software_async_flow.c",
    "tests/integration/m5_northbound.py",
    "tests/integration/m5_release.py",
    "tests/integration/m5_requests.py",
    "tests/integration/managed_routing.py",
    "tests/unit/test_flow_contract.c",
    "tests/unit/test_flow_configuration.c",
    "tests/unit/test_flow_management.c",
    "tests/unit/test_flow_request.c",
    "tests/unit/test_flow_store.c",
    "tests/unit/test_flow_arp.c",
    "tests/unit/test_flow_conntrack.c",
    "tests/unit/test_flow_nd6.c",
    "tests/unit/test_flow_routing.c",
    "tests/unit/test_flow_state.c",
    "tests/unit/test_flow_template.c",
    "tests/unit/test_runtime_workers.c",
    "tests/unit/test_numa.c",
    "tests/unit/test_stats.c",
    "tests/unit/test_software_count_batch.c",
    "tests/unit/flow_state_fixture.h",
    "tests/unit/test_flow_shared_count.c",
    "tests/unit/test_northbound.py",
    "tests/unit/test_m5_release.py",
    "tests/unit/test_m5_production_acceptance.py",
})
# Source copies allow actual line anchors to work in an ordinary local browser
(OUT/"sources").mkdir(exist_ok=True)
for file in sorted(files):
    text=(ROOT/file).read_text(encoding="utf-8")
    lines="".join('<div class="line" id="L'+str(i)+'"><a href="#L'+str(i)+'">'+str(i)+'</a><code>'+H(l)+'</code></div>' for i,l in enumerate(text.splitlines(),1))
    body='<!doctype html><html lang="zh-CN"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>'+H(file)+'</title><style>body{font:14px/1.7 Consolas,"Microsoft YaHei",monospace;margin:20px;color:#183047;background:#f7f9fc}.line{display:flex;gap:16px;scroll-margin-top:20px}.line a{min-width:4em;color:#526579;text-align:right}.line code{white-space:pre-wrap;overflow-wrap:anywhere}.line:target{background:#ffe3a4}header{position:sticky;top:0;padding:12px;background:#eef4fb}a{color:#215ba4}</style><header><a href="../index.html">学习目录</a> · '+H(file)+' · 当前源码副本，修改源码后需重新构建</header>'+lines+'</html>'
    (OUT/"sources"/fname(file)).write_text(body,encoding="utf-8")
build_notes(OUT, {(ROOT/file).resolve(): "sources/"+fname(file) for file in files}, ref)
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
            ("7.2","UDP 9000 从规则安装到新进程恢复","project-review.md#72-udp-9000-从规则安装到新进程恢复"),
            ("7.3","从启动到退出看三个包的去向","project-review.md#73-从启动到退出看三个包的去向"),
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
            ("14.5","候选进程怎样登记身份并通过就绪检查","managed-release.md#145-候选进程怎样登记身份并通过就绪检查"),
            ("14.6","升级中断后，怎样决定继续切换还是恢复旧版本","managed-release.md#146-升级中断后怎样决定继续切换还是恢复旧版本"),
            ("14.7","滚动升级怎样确认还有足够实例就绪","managed-release.md#147-滚动升级怎样确认还有足够实例就绪"),
            ("14.8","安装前怎样核对发布包的摘要和内容","managed-release.md#148-安装前怎样核对发布包的摘要和内容"),
            ("14.9","校验通过的版本怎样写入发布目录","managed-release.md#149-校验通过的版本怎样写入发布目录"),
            ("14.10","怎样用两次独立构建验证二进制可复现","managed-release.md#1410-怎样用两次独立构建验证二进制可复现"),
            ("14.11","两次构建怎样统一路径并记录工具链","managed-release.md#1411-两次构建怎样统一路径并记录工具链"),
            ("14.12","源码归档怎样生成，报告里的两种源码摘要有什么用","managed-release.md#1412-源码归档怎样生成报告里的两种源码摘要有什么用"),
            ("14.13","发布生命周期测试怎样验证切换和回滚","managed-release.md#1413-发布生命周期测试怎样验证切换和回滚"),
            ("14.14","怎样区分控制进程中断和 daemon 崩溃","managed-release.md#1414-怎样区分控制进程中断和-daemon-崩溃"),
            ("14.15","TAP 验收怎样确认升级后 DROP 仍生效","managed-release.md#1415-tap-验收怎样确认升级后-drop-仍生效"),
            ("14.16","联合验收怎样核对发布测试报告","managed-release.md#1416-联合验收怎样核对发布测试报告"),
            ("14.17","普通和 TAP 发布报告怎样对应到同一套构建","managed-release.md#1417-普通和-tap-发布报告怎样对应到同一套构建"),
            ("14.18","复现报告怎样与正式发布输入对齐","managed-release.md#1418-复现报告怎样与正式发布输入对齐"),
            ("14.19","性能报告的五轮样本怎样复算","managed-release.md#1419-性能报告的五轮样本怎样复算"),
            ("14.20","四份性能报告怎样合成八项门槛结果","managed-release.md#1420-四份性能报告怎样合成八项门槛结果"),
            ("14.21","软件验收报告怎样写出最终结论","managed-release.md#1421-软件验收报告怎样写出最终结论"),
            ("14.22","单套构建怎样生成联合验收的输入报告","managed-release.md#1422-单套构建怎样生成联合验收的输入报告"),
            ("14.23","怎样确认单测没少跑并检查 sanitizer 日志","managed-release.md#1423-怎样确认单测没少跑并检查-sanitizer-日志"),
            ("14.24","验收怎样核对运行前后的源码和程序","managed-release.md#1424-验收怎样核对运行前后的源码和程序"),
            ("14.25","重启测试怎样用两个全新进程验证规则恢复","managed-release.md#1425-重启测试怎样用两个全新进程验证规则恢复"),
            ("14.26","持久规则批量更新怎样把两条变更一起发布","managed-release.md#1426-持久规则批量更新怎样把两条变更一起发布"),
            ("14.27","软件规则已发布后，怎样确认这一批已经写盘","managed-release.md#1427-软件规则已发布后怎样确认这一批已经写盘"),
            ("14.28","重启时怎样用原版本恢复两条规则","managed-release.md#1428-重启时怎样用原版本恢复两条规则"),
            ("14.29","重放中途失败，已恢复的规则怎样清理","managed-release.md#1429-重放中途失败已恢复的规则怎样清理"),
            ("14.30","状态文件怎样挡住第二个写入进程","managed-release.md#1430-状态文件怎样挡住第二个写入进程"),
            ("14.31","状态文件损坏时，启动会在哪一步拒绝","managed-release.md#1431-状态文件损坏时启动会在哪一步拒绝"),
            ("14.32","状态文件怎样选择格式版本并读取旧文件","managed-release.md#1432-状态文件怎样选择格式版本并读取旧文件"),
            ("14.33","单条规则怎样写进状态文件并读回","managed-release.md#1433-单条规则怎样写进状态文件并读回"),
            ("14.34","重启时怎样核对规则和所属模板","managed-release.md#1434-重启时怎样核对规则和所属模板"),
            ("14.35","规则都匹配模板，为什么还会返回 -ENOSPC","managed-release.md#1435-规则都匹配模板为什么还会返回-enospc"),
            ("14.36","重启时怎样检查路由和网口绑定","managed-release.md#1436-重启时怎样检查路由和网口绑定"),
            ("14.37","重启时怎样核对连接跟踪策略","managed-release.md#1437-重启时怎样核对连接跟踪策略"),
            ("14.38","重启时怎样核对 ND 和 ARP 的本机地址","managed-release.md#1438-重启时怎样核对-nd-和-arp-的本机地址"),
            ("14.39","重启时怎样核对请求回执","managed-release.md#1439-重启时怎样核对请求回执"),
            ("15.1","三个包怎样从网卡进入程序","rx-tx.md#151-三个包怎样从网卡进入程序"),
            ("15.2","发送返回后，谁把 mbuf 还给池","rx-tx.md#152-发送返回后谁把-mbuf-还给池"),
            ("15.3","池里还有多少可用的 mbuf","rx-tx.md#153-池里还有多少可用的-mbuf"),
            ("15.4","两条队列怎样选出两个工作核","rx-tx.md#154-两条队列怎样选出两个工作核"),
            ("15.5","RSS 怎样把包分给不同的 worker","rx-tx.md#155-rss-怎样把包分给不同的-worker"),
            ("15.6","怎样确认两条 RX 队列都在收包","rx-tx.md#156-怎样确认两条-rx-队列都在收包"),
            ("16.1","批量收包能省下多少次调用","performance.md#161-批量收包能省下多少次调用"),
            ("16.2","哪些工作逐包做，哪些按批做","performance.md#162-哪些工作逐包做哪些按批做"),
            ("16.3","同一条规则命中 11 次，COUNT 写几次","performance.md#163-同一条规则命中-11-次count-写几次"),
            ("16.4","缓存行对齐后，为什么仍有写入成本","performance.md#164-缓存行对齐后为什么仍有写入成本"),
            ("16.5","并发读统计，为什么数字会暂时对不上","performance.md#165-并发读统计为什么数字会暂时对不上"),
            ("16.6","怎样用对照实验定位开销","performance.md#166-怎样用对照实验定位开销"),
            ("17.1","给 COUNT 满表边界补一条回归测试","count-debug.md#171-给-count-满表边界补一条回归测试"),
            ("17.2","怎样构造刚好填满的批次","count-debug.md#172-怎样构造刚好填满的批次"),
            ("17.3","第 33 包和第 34 包分别检查什么","count-debug.md#173-第-33-包和第-34-包分别检查什么"),
            ("17.4","为什么只看最终计数会漏掉错误","count-debug.md#174-为什么只看最终计数会漏掉错误"),
            ("17.5","用 GDB 找到提前提交的那个包","count-debug.md#175-用-gdb-找到提前提交的那个包"),
            ("17.6","怎样验证回归测试有效","count-debug.md#176-怎样验证回归测试有效"),
            ("18.1","同一条 COUNT 查询怎样走到网卡","flow-query.md#181-同一条-count-查询怎样走到网卡"),
            ("18.2","规则 ID 怎样找到驱动句柄","flow-query.md#182-规则-id-怎样找到驱动句柄"),
            ("18.3","rte_flow_query 怎样进入 PMD","flow-query.md#183-rte_flow_query-怎样进入-pmd"),
            ("18.4","零命中和缺少计数怎样区分","flow-query.md#184-零命中和缺少计数怎样区分"),
            ("18.5","用 GDB 核对六次 COUNT 查询","flow-query.md#185-用-gdb-核对六次-count-查询"),
            ("18.6","SmartNIC 和 DPU 上谁在转发","flow-query.md#186-smartnic-和-dpu-上谁在转发"),
            ("18.7","用六个包核对三份证据","flow-query.md#187-用六个包核对三份证据"),
            ("18.8","真机验收还缺什么","flow-query.md#188-真机验收还缺什么"),
            ("19.1","从 transfer 规划追到计数查询","transfer-review.md#191-从-transfer-规划追到计数查询"),
            ("19.2","三个端口怎样生成两个方向","transfer-review.md#192-三个端口怎样生成两个方向"),
            ("19.3","只规划和实际安装在哪里分开","transfer-review.md#193-只规划和实际安装在哪里分开"),
            ("19.4","为什么版本 2 查不到规则 100","transfer-review.md#194-为什么版本-2-查不到规则-100"),
            ("19.5","两个方向计数相同，怎样确认查对了规则","transfer-review.md#195-两个方向计数相同怎样确认查对了规则"),
            ("19.6","新规则被拒绝后怎样核对旧规则","transfer-review.md#196-新规则被拒绝后怎样核对旧规则"),
            ("19.7","用断点和两个错误副本验证结论","transfer-review.md#197-用断点和两个错误副本验证结论"),
            ("20.1","同样删除一次，为什么结果不同","transfer-rollback.md#201-同样删除一次为什么结果不同"),
            ("20.2","第二条校验失败，第一条装了吗","transfer-rollback.md#202-第二条校验失败第一条装了吗"),
            ("20.3","第二条创建失败，先撤销哪一条","transfer-rollback.md#203-第二条创建失败先撤销哪一条"),
            ("20.4","回滚两条规则，为什么只删一次","transfer-rollback.md#204-回滚两条规则为什么只删一次"),
            ("20.5","三个错误码分别说明什么","transfer-rollback.md#205-三个错误码分别说明什么"),
            ("20.6","规则表为空，为什么还要清理","transfer-rollback.md#206-规则表为空为什么还要清理"),
            ("20.7","清理成功后为什么仍然不能安装","transfer-rollback.md#207-清理成功后为什么仍然不能安装"),
            ("20.8","用 GDB 核对三条失败路径","transfer-rollback.md#208-用-gdb-核对三条失败路径"),
            ("21.1","谁启动了第二个进程","process-replay.md#211-谁启动了第二个进程"),
            ("21.2","规则 700 和 701 为什么各有两个版本","process-replay.md#212-规则-700-和-701-为什么各有两个版本"),
            ("21.3","创建新规则失败后为什么剩三个对象","process-replay.md#213-创建新规则失败后为什么剩三个对象"),
            ("21.4","删除旧规则失败后为什么只剩一个","process-replay.md#214-删除旧规则失败后为什么只剩一个"),
            ("21.5","谁先停下 worker","process-replay.md#215-谁先停下-worker"),
            ("21.6","清理成功后为什么退出码是 1","process-replay.md#216-清理成功后为什么退出码是-1"),
            ("21.7","新进程怎样恢复旧配置","process-replay.md#217-新进程怎样恢复旧配置"),
            ("21.8","用两个进程验证快照重放","process-replay.md#218-用两个进程验证快照重放"),
            ("22.1","为什么要启动三个进程","startup-isolation.md#221-为什么要启动三个进程"),
            ("22.2","文件完整为什么还会恢复失败","startup-isolation.md#222-文件完整为什么还会恢复失败"),
            ("22.3","文件有两条规则为什么只能看到一个句柄","startup-isolation.md#223-文件有两条规则为什么只能看到一个句柄"),
            ("22.4","worker 没启动谁在处理管理请求","startup-isolation.md#224-worker-没启动谁在处理管理请求"),
            ("22.5","怎样核对隔离现场","startup-isolation.md#225-怎样核对隔离现场"),
            ("22.6","清理为什么要重试两次","startup-isolation.md#226-清理为什么要重试两次"),
            ("22.7","第三个进程怎样确认恢复成功","startup-isolation.md#227-第三个进程怎样确认恢复成功"),
            ("22.8","用三个进程复现启动隔离","startup-isolation.md#228-用三个进程复现启动隔离"),
            ("23.1","旧进程退出后谁来清理","shared-recovery.md#231-旧进程退出后谁来清理"),
            ("23.2","计数器 900 的版本为什么是 3","shared-recovery.md#232-计数器-900-的版本为什么是-3"),
            ("23.3","两个文件各自记什么","shared-recovery.md#233-两个文件各自记什么"),
            ("23.4","新进程为什么在配置网口前退出","shared-recovery.md#234-新进程为什么在配置网口前退出"),
            ("23.5","清理候选为零说明什么","shared-recovery.md#235-清理候选为零说明什么"),
            ("23.6","确认清理后怎样恢复原版本","shared-recovery.md#236-确认清理后怎样恢复原版本"),
            ("23.7","901 创建失败为什么也要核对","shared-recovery.md#237-901-创建失败为什么也要核对"),
            ("23.8","复现异常退出与按原版本恢复","shared-recovery.md#238-复现异常退出与按原版本恢复"),
            ("24.1","为什么同一个计数器有两次创建记录","shared-retry.md#241-为什么同一个计数器有两次创建记录"),
            ("24.2","第一次失败后为什么能立即重试","shared-retry.md#242-第一次失败后为什么能立即重试"),
            ("24.3","两条规则怎样共用一个计数器","shared-retry.md#243-两条规则怎样共用一个计数器"),
            ("24.4","日志里有失败记录为什么还能引用","shared-retry.md#244-日志里有失败记录为什么还能引用"),
            ("24.5","删掉规则 100 为什么还不能删计数器","shared-retry.md#245-删掉规则-100-为什么还不能删计数器"),
            ("24.6","五次创建为什么只占四个日志槽位","shared-retry.md#246-五次创建为什么只占四个日志槽位"),
            ("24.7","对象都删完了为什么清理还报错","shared-retry.md#247-对象都删完了为什么清理还报错"),
            ("24.8","复现同版本重试与引用变化","shared-retry.md#248-复现同版本重试与引用变化"),
            ("25.1","同一个驱动错误为什么有两种返回值","shared-faults.md#251-同一个驱动错误为什么有两种返回值"),
            ("25.2","有槽位为什么还不能引用","shared-faults.md#252-有槽位为什么还不能引用"),
            ("25.3","驱动说成功却没有句柄怎么办","shared-faults.md#253-驱动说成功却没有句柄怎么办"),
            ("25.4","两种 EBUSY 怎样分清","shared-faults.md#254-两种-ebusy-怎样分清"),
            ("25.5","三次同步失败分别卡在哪里","shared-faults.md#255-三次同步失败分别卡在哪里"),
            ("25.6","为什么重新打开文件后状态变了","shared-faults.md#256-为什么重新打开文件后状态变了"),
            ("25.7","为什么只有两种模式能自动清空日志","shared-faults.md#257-为什么只有两种模式能自动清空日志"),
            ("25.8","复跑七种故障并用断点核对","shared-faults.md#258-复跑七种故障并用断点核对"),
            ("26.1","从架构图找到一条规则和一个包","udp-path.md#261-从架构图找到一条规则和一个包"),
            ("26.2","两条命令怎样填进同一种请求","udp-path.md#262-两条命令怎样填进同一种请求"),
            ("26.3","谁决定最终由软件还是网卡执行","udp-path.md#263-谁决定最终由软件还是网卡执行"),
            ("26.4","一个 64 字节的包怎样命中规则","udp-path.md#264-一个-64-字节的包怎样命中规则"),
            ("26.5","已经丢弃为什么查到零包","udp-path.md#265-已经丢弃为什么查到零包"),
            ("26.6","网卡路径怎样查到同一条规则","udp-path.md#266-网卡路径怎样查到同一条规则"),
            ("26.7","改成 9001 以后旧计数去了哪里","udp-path.md#267-改成-9001-以后旧计数去了哪里"),
            ("26.8","从实验记录回到自己的调试入口","udp-path.md#268-从实验记录回到自己的调试入口"),
            ("27.1","查旧版本时终端少了什么","count-error.md#271-查旧版本时终端少了什么"),
            ("27.2","从命令找到规则和版本","count-error.md#272-从命令找到规则和版本"),
            ("27.3","服务端为什么拒绝这次查询","count-error.md#273-服务端为什么拒绝这次查询"),
            ("27.4","怎样只改普通文本错误","count-error.md#274-怎样只改普通文本错误"),
            ("27.5","如何查到当前版本","count-error.md#275-如何查到当前版本"),
            ("27.6","用断点核对请求和响应","count-error.md#276-用断点核对请求和响应"),
            ("27.7","用回归测试守住输出边界","count-error.md#277-用回归测试守住输出边界"),
            ("27.8","从本地实验走到 Linux 双进程","count-error.md#278-从本地实验走到-linux-双进程"),
            ("28.1","从一次查询看两个进程","linux-debug.md#281-从一次查询看两个进程"),
            ("28.2","怎样编译带符号的程序","linux-debug.md#282-怎样编译带符号的程序"),
            ("28.3","两个虚拟网口如何启动","linux-debug.md#283-两个虚拟网口如何启动"),
            ("28.4","客户端怎样发出请求","linux-debug.md#284-客户端怎样发出请求"),
            ("28.5","服务端在哪里处理请求","linux-debug.md#285-服务端在哪里处理请求"),
            ("28.6","断点怎样区分两种错误","linux-debug.md#286-断点怎样区分两种错误"),
            ("28.7","更新规则后怎样验证","linux-debug.md#287-更新规则后怎样验证"),
            ("28.8","从临时部署走向内存管理","linux-debug.md#288-从临时部署走向内存管理"),
            ("29.1","从启动参数分清三种大小","memory-dma.md#291-从启动参数分清三种大小"),
            ("29.2","普通页和大页在哪里分开","memory-dma.md#292-普通页和大页在哪里分开"),
            ("29.3","两个网口如何共用一个池","memory-dma.md#293-两个网口如何共用一个池"),
            ("29.4","一个 mbuf 里有什么","memory-dma.md#294-一个-mbuf-里有什么"),
            ("29.5","报文起点和长度怎么变","memory-dma.md#295-报文起点和长度怎么变"),
            ("29.6","CPU 和设备怎样找到同一段数据","memory-dma.md#296-cpu-和设备怎样找到同一段数据"),
            ("29.7","哪一刻缓冲区才归还","memory-dma.md#297-哪一刻缓冲区才归还"),
            ("29.8","从内存池接到收包队列","memory-dma.md#298-从内存池接到收包队列"),
            ("30.1","从收包入口认清四个参数","pmd-io.md#301-从收包入口认清四个参数"),
            ("30.2","端口和队列怎样找到驱动","pmd-io.md#302-端口和队列怎样找到驱动"),
            ("30.3","软件环怎样交出三个包","pmd-io.md#303-软件环怎样交出三个包"),
            ("30.4","物理网卡怎样交出一个包","pmd-io.md#304-物理网卡怎样交出一个包"),
            ("30.5","三个包怎样进入发送队列","pmd-io.md#305-三个包怎样进入发送队列"),
            ("30.6","发送只接收一个包时谁来释放","pmd-io.md#306-发送只接收一个包时谁来释放"),
            ("30.7","网卡读完以后怎样回收","pmd-io.md#307-网卡读完以后怎样回收"),
            ("30.8","从队列分工进入多核并发","pmd-io.md#308-从队列分工进入多核并发"),
            ("31.1","两个 worker 怎样分队列","multicore.md#311-两个-worker-怎样分队列"),
            ("31.2","主线程怎样启动两个 worker","multicore.md#312-主线程怎样启动两个-worker"),
            ("31.3","读到 RUNNING 能确定什么","multicore.md#313-读到-running-能确定什么"),
            ("31.4","为什么统计可以用 relaxed","multicore.md#314-为什么统计可以用-relaxed"),
            ("31.5","新规则怎样被另一个核看见","multicore.md#315-新规则怎样被另一个核看见"),
            ("31.6","旧表为什么还不能释放","multicore.md#316-旧表为什么还不能释放"),
            ("31.7","两个 worker 怎样安全退出","multicore.md#317-两个-worker-怎样安全退出"),
            ("31.8","从收发计数到性能基线","multicore.md#318-从收发计数到性能基线"),
            ("32.1","从累计计数算出速率","throughput.md#321-从累计计数算出速率"),
            ("32.2","怎样固定一轮压测的条件","throughput.md#322-怎样固定一轮压测的条件"),
            ("32.3","预热和正式计时怎样分开","throughput.md#323-预热和正式计时怎样分开"),
            ("32.4","出口究竟收到了多少包","throughput.md#324-出口究竟收到了多少包"),
            ("32.5","只改收包上限会怎样","throughput.md#325-只改收包上限会怎样"),
            ("32.6","出口拥塞时包丢在哪里","throughput.md#326-出口拥塞时包丢在哪里"),
            ("32.7","五轮数据怎样比较","throughput.md#327-五轮数据怎样比较"),
            ("32.8","从软件计数走向硬件验证","throughput.md#328-从软件计数走向硬件验证"),
            ("33.1","查到命中就能确认卸载吗","nic-proof.md#331-查到命中就能确认卸载吗"),
            ("33.2","强制网卡执行时谁拒绝了规则","nic-proof.md#332-强制网卡执行时谁拒绝了规则"),
            ("33.3","允许回退后规则装在哪里","nic-proof.md#333-允许回退后规则装在哪里"),
            ("33.4","用 110 个包核对软件路径","nic-proof.md#334-用-110-个包核对软件路径"),
            ("33.5","真机预检为什么停在这里","nic-proof.md#335-真机预检为什么停在这里"),
            ("33.6","怎样证明报文由网卡转发","nic-proof.md#336-怎样证明报文由网卡转发"),
            ("33.7","哪一项不符会推翻结论","nic-proof.md#337-哪一项不符会推翻结论"),
            ("33.8","从验收结果到独立开发","nic-proof.md#338-从验收结果到独立开发"),
            ("34.1","从两次查询提炼需求","rule-inspect.md#341-从两次查询提炼需求"),
            ("34.2","为什么选择一次请求","rule-inspect.md#342-为什么选择一次请求"),
            ("34.3","命令怎样变成请求","rule-inspect.md#343-命令怎样变成请求"),
            ("34.4","服务端怎样固定规则版本","rule-inspect.md#344-服务端怎样固定规则版本"),
            ("34.5","没有计数和零命中怎样区分","rule-inspect.md#345-没有计数和零命中怎样区分"),
            ("34.6","测试怎样覆盖失败分支","rule-inspect.md#346-测试怎样覆盖失败分支"),
            ("34.7","在 Linux 运行真实命令","rule-inspect.md#347-在-linux-运行真实命令"),
            ("34.8","回到项目整体架构","rule-inspect.md#348-回到项目整体架构")]
for id,title,href in [(id,title,rel(path,OUT)) for id,title,path in allpages]+note_cards:
    status=progress["sections"][id]
    cards+='<a class="card entry" href="'+H(note_href(href))+'"><h2>'+H(id+" "+title)+'</h2><p class="study-status">'+H(status["status"])+'</p><p>'+H(status["detail"])+'</p></a>'
material=progress.get("material_sync")
material_links=('''<details id="material-sync"><summary>最近补齐的讲解 · '''+H(material["updated_at"])+'''</summary><p>'''+H(material["description"])+'''</p><ul>'''+''.join('<li><a href="'+H(note_href(t["href"]))+'">'+H(t["title"])+'</a></li>' for t in material["topics"])+'''</ul></details>''') if material else ''
progress_panel='''<section class="card learning-progress" id="learning-progress" aria-labelledby="progress-title">
<div class="eyebrow">学习进度 · 更新于 <time id="progress-date" datetime="'''+H(progress["updated_at"])+'''">'''+H(progress["updated_at"])+'''</time></div>
<h2 id="progress-title">当前停在：'''+H(progress["current"]["title"])+'''</h2>
<p>'''+H(progress["summary"])+'''</p>
<p><a id="progress-review" href="notes.html#progress-248">项目架构图与 24 章学习进度</a> · <a href="notes.html#udp-path--261-从架构图找到一条规则和一个包">UDP 9000 三条路径对照</a> · <a href="notes.html#count-error--271-查旧版本时终端少了什么">count 版本提示</a> · <a href="notes.html#linux-debug--281-从一次查询看两个进程">Linux 双进程调试</a> · <a href="notes.html#memory-dma--291-从启动参数分清三种大小">内存、大页与 DMA</a> · <a href="notes.html#pmd-io--301-从收包入口认清四个参数">PMD 与网卡收发</a> · <a href="notes.html#multicore--311-两个-worker-怎样分队列">多核并发与内存模型</a> · <a href="notes.html#throughput--321-从累计计数算出速率">性能压测与瓶颈定位</a> · <a href="notes.html#nic-proof--331-查到命中就能确认卸载吗">真机硬件卸载</a> · <a href="notes.html#rule-inspect--341-从两次查询提炼需求">独立设计与开发业务模块</a> · <a href="notes.html#progress-248--第-25-至-34-章的规划">后续规划</a> · <a href="notes.html#progress-1436">14.36 历史盘点</a></p>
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
print("Built",len(allpages)+len(note_cards),"learning entries and",len(files),"source views")

