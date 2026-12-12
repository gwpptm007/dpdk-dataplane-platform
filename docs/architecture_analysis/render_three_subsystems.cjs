/**
 * 从同目录的 Markdown 和 SVG 总图生成单文件离线图册。只对仓库内受信任的原稿使用。
 * 生成时需要 Node.js 22+ 和本机 Chrome 或 Edge，阅读时不需要这些依赖。
 * 安装到仓库外的临时目录，以下命令在仓库根目录执行（PowerShell）。
 *
 * $deps = Join-Path $env:TEMP 'dppd-architecture-tools'
 * npm.cmd install --prefix $deps --no-save --package-lock=false --ignore-scripts mermaid@11.12.0 marked@15.0.12 playwright-core@1.56.1
 * $env:NODE_PATH = Join-Path $deps 'node_modules'
 * node docs/architecture_analysis/render_three_subsystems.cjs
 *
 * 其他环境可设置 CHROME_PATH 和 NODE_PATH。提交时一并核对原稿和 HTML。
 */
const fs = require('node:fs')
const path = require('node:path')
const { marked } = require('marked')
const { chromium } = require('playwright-core')
const name = 'three_subsystems_architecture_v2'
const source = path.join(__dirname, name + '.md')
const target = path.join(__dirname, name + '.html')
const md = fs.readFileSync(source, 'utf8')
const overview = 'three_subsystems_overview_v2.svg'
const root = path.resolve(__dirname, '../..')
const chrome = [
    process.env.CHROME_PATH, 'C:/Program Files/Google/Chrome/Application/chrome.exe',
    'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe', '/usr/bin/chromium',
    '/usr/bin/google-chrome', '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome'
].find(p => p && fs.existsSync(p))

// 浏览器只在生成阶段使用 Mermaid。将每幅图的矢量内容保存在离线页面里。
async function render() {
    if (!chrome) throw Error('请设置 CHROME_PATH，指定本机浏览器')
    const browser = await chromium.launch({ executablePath: chrome, headless: true })
    try {
        const page = await browser.newPage({ viewport: { width: 1100, height: 820 } })
        await page.route('**/*', route => route.abort())
        await page.setContent('<!doctype html><meta charset="utf-8"><article>' + marked.parse(md) + '</article>')
        await page.addScriptTag({ path: require.resolve('mermaid').replace(/mermaid\.core\.mjs$/, 'mermaid.min.js') })
        return await page.evaluate(buildArticle, {
            filename: overview, svg: fs.readFileSync(path.join(__dirname, overview), 'utf8')
        })
    } finally {
        await browser.close()
    }
}

async function buildArticle(overview) {
    const el = (tag, cls, text) => {
        const node = document.createElement(tag)
        if (cls) node.className = cls
        if (text) node.textContent = text
        return node
    }
    const article = document.querySelector('article')
    const title = article.querySelector('h1')
    const meta = article.querySelector('p')
    const pinned = meta.querySelector('a').href.replace('/commit/', '/blob/')
    const intro = el('div', 'intro')
    const top = el('div', 'summary')
    const nav = el('nav')
    const headings = Array.from(article.querySelectorAll('h2,h3'))
    for (const h of headings) {
        const text = h.textContent
        const chapter = h.tagName === 'H2'
        h.id = text.toLowerCase().replace(/[^\p{L}\p{N}\s_-]/gu, '').replace(/ /g, '-')
        const [num, ...rest] = text.split(' ')
        const a = el('a', chapter ? 'major' : 'minor')
        a.href = '#' + h.id
        a.append(el('span', 'secnum', num.padStart(2, '0')), el('span', '', rest.join(' ')))
        h.replaceChildren(el('span', 'secnum', num.padStart(2, '0')), rest.join(' '))
        nav.append(a)
    }
    // 扉页与快速索引沿用原稿首段及问题表格。
    const original = title.textContent
    const lead = meta.nextElementSibling.nextElementSibling
    const sublead = lead.nextElementSibling
    const links = sublead.nextElementSibling
    for (const tr of links.querySelectorAll('tbody tr')) {
        const a = tr.querySelector('a')
        a.title = tr.cells[0].textContent
        a.replaceChildren(el('b', '', a.textContent), el('span', '', a.title))
        top.append(a)
    }
    const index = el('details', 'index')
    index.append(el('summary', '', '按问题查找章节'), sublead, top)
    intro.append(lead, index)
    const metadata = meta.innerHTML
    for (const item of Array.from(article.children)) {
        if (item === headings[0]) break
        item.remove()
    }
    article.prepend(intro)
    for (const table of article.querySelectorAll('table')) {
        const wrapper = el('div', 'tablewrap')
        table.replaceWith(wrapper)
        wrapper.append(table)
    }
    for (const a of article.querySelectorAll('a[href]')) {
        const href = decodeURIComponent(a.getAttribute('href'))
        if (href.startsWith('#') && !document.getElementById(href.slice(1))) throw Error('章节不存在 ' + href)
        if (href.startsWith('../') || /^[\w-]+\.md/.test(href)) {
            const relative = new URL(href, 'https://repo.local/docs/architecture_analysis/')
            a.dataset.repo = pinned + relative.pathname + relative.hash
            a.dataset.local = href
            a.target = '_blank'
            a.rel = 'noopener'
        }
    }
    mermaid.initialize({
        startOnLoad: false, securityLevel: 'strict', deterministicIds: true,
        deterministicIDSeed: 'dppd-v2', theme: 'base', htmlLabels: false,
        fontFamily: 'Microsoft YaHei, PingFang SC, Arial, sans-serif',
        themeVariables: {
            fontSize: '16px', primaryColor: '#e9f5f3', primaryTextColor: '#103e43',
            primaryBorderColor: '#4d9d92', secondaryColor: '#e9f1f8', tertiaryColor: '#f4f8fa',
            clusterBkg: '#f6f9fa', clusterBorder: '#bdd1d1', edgeLabelBackground: '#ffffff',
            lineColor: '#456878', textColor: '#163546', noteBkgColor: '#fff2d3',
            noteTextColor: '#49381b', noteBorderColor: '#d6a74e', actorBkg: '#e6f4f0',
            actorTextColor: '#12423f', actorBorder: '#4e9c8d', actorLineColor: '#9bb8bb',
            signalTextColor: '#173749', signalColor: '#245972', labelBoxBkgColor: '#f2f6fa',
            labelBoxBorderColor: '#9fb9c2', labelTextColor: '#234053', loopTextColor: '#234053'
        },
        flowchart: { curve: 'basis', nodeSpacing: 34, rankSpacing: 38, padding: 12, wrappingWidth: 230 },
        sequence: { useMaxWidth: true, diagramMarginY: 14, actorMargin: 40, messageMargin: 24, mirrorActors: false }
    })
    // 总图使用手工排版的 SVG。嵌入同一个图集，离线时也能缩放、搜索和导出。
    const defs = Array.from(article.querySelectorAll('img, code.language-mermaid'))
    if (defs[0]?.getAttribute('src') !== overview.filename) throw Error('原稿首图应为 ' + overview.filename)
    for (const [i, src] of defs.entries()) {
        const isOverview = i === 0
        if (!isOverview && src.matches('img')) throw Error('未处理的图片 ' + src.getAttribute('src'))
        const label = isOverview ? src.alt : src.textContent.match(/^\s*%% (.+)$/m)[1]
        const svg = isOverview ? overview.svg : (await mermaid.render('dppd' + (i - 1), src.textContent)).svg
        const fig = el('figure', isOverview ? 'overview' : '')
        fig.id = 'figure-' + (i + 1)
        const cap = el('figcaption')
        cap.append(el('span', 'tag', '图 ' + String(i + 1).padStart(2,'0')), el('strong', '', label))
        const btn = el('button', 'expand', '放大 ↗')
        btn.setAttribute('aria-label', '放大 ' + label)
        cap.append(btn)
        const canvas = el('div', 'canvas')
        canvas.innerHTML = svg
        const image = canvas.querySelector('svg')
        image.setAttribute('aria-label', label)
        const box = image.viewBox.baseVal
        if (!(box.width > 0 && box.height > 0) || image.querySelector('script')) throw Error(label)
        fig.append(cap,canvas)
        src.parentNode.replaceWith(fig)
    }
    // 总图下的案例链接既是正文索引，也是放大视图的高亮入口。
    const examples = article.querySelectorAll('.overview + p + ul li')
    if (!examples.length) throw Error('缺少总图案例')
    for (const item of examples) {
        const key = item.querySelector('a').hash.match(/^#(\d+)-/)[1]
        if (!article.querySelector(`.overview [data-cases~="${key}"]`)) throw Error('总图未标记案例 ' + key)
        item.dataset.example = key
    }
    if (!defs.length || !headings.length || !original) throw Error('原稿结构不完整')
    return { title: original, meta: metadata, toc: nav.innerHTML, body: article.innerHTML, count: defs.length }
}

// 离线阅读器。正文和图集共享同一个 figure，缩放时移动 SVG，避免重复的 marker ID。
function reader() {
    const one = (s, node = document) => node.querySelector(s)
    const all = (s, node = document) => Array.from(node.querySelectorAll(s))
    const body = document.body
    const tabs = all('[data-mode]')
    const headings = all('article h2,article h3')
    const nav = all('nav a')
    const charts = all('article figure')
    const dialog = one('dialog')
    const stage = one('.stage')
    const input = one('#filter')
    let readingY = 0, chart = null, zoom = 1, position = 0, dragging
    const gallery = () => body.classList.contains('gallery')
    function mode(view, jump) {
        if (view === gallery()) return
        if (view) readingY = scrollY
        body.classList.toggle('gallery', view)
        tabs.forEach(b => b.setAttribute('aria-pressed', String(b.dataset.mode === (view ? 'gallery' : 'read'))))
        if (jump) scrollTo(0, view ? 0 : readingY)
        progress()
    }
    tabs.forEach(b => b.onclick = () => mode(b.dataset.mode === 'gallery', true))
    function progress() {
        const current = headings.findLastIndex(h => h.getBoundingClientRect().top <= 118)
        nav.forEach((n,i) => {
            const active = !gallery() && i === current
            if (active && !n.classList.contains('active') && !n.hidden && innerWidth>940 && !input.value) {
                const pos = n.getBoundingClientRect()
                if (pos.top<72 || pos.bottom>innerHeight-10) one('aside').scrollTop+=pos.top-innerHeight/3
            }
            n.classList.toggle('active', active)
        })
        one('#progress').style.width = 100 * scrollY / Math.max(1, document.documentElement.scrollHeight-innerHeight) + '%'
    }
    addEventListener('scroll', progress, {passive:true})
    addEventListener('resize',progress)
    all('a[href^="#"]').forEach(a => a.onclick = () => {
        mode(false, false)
        body.classList.remove('drawer')
        const node = document.getElementById(decodeURIComponent(a.hash.slice(1)))
        if (node) requestAnimationFrame(()=>node.scrollIntoView())
    })
    one('#menu').onclick = () => body.classList.toggle('drawer')
    one('#shade').onclick = () => body.classList.remove('drawer')
    const text = headings.map(h => {
        let part = h.textContent, n=h.nextElementSibling
        while (n && !n.matches('h2,h3')) {part+=' '+n.textContent;n=n.nextElementSibling}
        return part.toLowerCase()
    })
    input.oninput=()=>{
        const key=input.value.trim().toLowerCase()
        nav.forEach((n,i)=>n.hidden = !!key && !text[i].includes(key))
        one('#empty').hidden = nav.some(a=>!a.hidden)
    }
    input.onkeydown=e=>{ if(e.key==='Enter') nav.find(n=>!n.hidden)?.click() }
    one('#local').onclick=e=>{
        const remote=e.currentTarget.getAttribute('aria-pressed')!=='true'
        e.currentTarget.setAttribute('aria-pressed',String(remote))
        e.currentTarget.textContent=remote?'源码 · GitHub':'源码 · 本地'
        all('a[data-repo]').forEach(a=>a.href=remote?a.dataset.repo:a.dataset.local)
    }
    function resize(value) {
        zoom=Math.max(0.1,Math.min(value,5))
        const svg=one('svg',stage)
        const box=svg.viewBox.baseVal
        const x=(stage.scrollLeft+stage.clientWidth/2)/Math.max(1,stage.scrollWidth)
        const y=(stage.scrollTop+stage.clientHeight/2)/Math.max(1,stage.scrollHeight)
        svg.style.width=box.width*zoom+'px'
        svg.style.height=box.height*zoom+'px'
        stage.scrollTo(x*stage.scrollWidth-stage.clientWidth/2,y*stage.scrollHeight-stage.clientHeight/2)
        one('#scale').textContent=Math.round(zoom*100)+'%'
    }
    function fit() {
        const b=one('svg',stage).viewBox.baseVal
        resize(Math.min((stage.clientWidth-44)/b.width,(stage.clientHeight-44)/b.height,1.8))
        stage.scrollTo(0,0)
    }
    function release() {
        if (!chart) return
        const svg=one('svg',stage)
        all('[data-cases].focus',svg).forEach(rect=>rect.classList.remove('focus'))
        svg.removeAttribute('style')
        one('.canvas',chart).append(svg)
        chart=null
    }
    const cases=one('#cases')
    function selectCase(button,item) {
        all('button',cases).forEach(b=>b.setAttribute('aria-pressed', String(b===button)))
        const key=item?.dataset.example
        all('[data-cases]',stage).forEach(rect=>{
            rect.classList.toggle('focus', rect.dataset.cases.split(' ').includes(key))
        })
        const link=item && one('a',item)
        one('#caseInfo').textContent=item ? item.textContent.slice(link.textContent.length).trim()
                                         : '选择案例，用橙色边框标出涉及的模块。'
        const jump=one('#caseJump')
        jump.hidden=!item
        if (item) {
            const section=document.getElementById(decodeURIComponent(link.hash.slice(1)))
            jump.textContent='读 '+one('.secnum',section).textContent+' →'
            jump.onclick=()=>{dialog.close();link.click()}
        }
    }
    const reset=one('#allCases')
    reset.onclick=()=>{selectCase(reset);fit()}
    for (const item of all('[data-example]')) {
        const b=document.createElement('button')
        b.textContent=one('a',item).textContent
        b.onclick=()=>{selectCase(b,item);fit()}
        one('.choices',cases).append(b)
    }
    function openChart(n) {
        release()
        position=(n+charts.length)%charts.length
        chart=charts[position]
        const svg=one('svg',chart)
        one('#caption').textContent=(position+1)+' / '+charts.length+'　'+one('strong',chart).textContent
        stage.append(svg)
        cases.hidden=!chart.classList.contains('overview')
        if (!cases.hidden) selectCase(reset)
        if(!dialog.open)dialog.showModal()
        fit()
    }
    charts.forEach((fig,i)=>{
        fig.onclick=()=>openChart(i)
        const link=document.createElement('button')
        link.className='context'
        link.textContent='读本节'
        link.onclick=e=>{e.stopPropagation();mode(false,false);fig.scrollIntoView()}
        one('figcaption',fig).append(link)
    })
    one('#overview').onclick=()=>{body.classList.remove('drawer');openChart(0)}
    one('#fit').onclick=fit
    one('#out').onclick=()=>resize(zoom/1.25)
    one('#in').onclick=()=>resize(zoom*1.25)
    one('#prev').onclick=()=>openChart(position-1)
    one('#next').onclick=()=>openChart(position+1)
    one('#download').onclick=()=>{
        const image=one('svg',stage).cloneNode(true)
        // 导出完整总图，去除阅读器临时标记。
        all('[data-cases].focus',image).forEach(rect=>rect.classList.remove('focus'))
        const [,,w,h]=image.getAttribute('viewBox').split(/\s+/).map(Number)
        image.removeAttribute('style')
        image.setAttribute('width',String(Math.ceil(w)))
        image.setAttribute('height',String(Math.ceil(h)))
        image.style.background='white'
        const vector=new XMLSerializer().serializeToString(image)
        const link=document.createElement('a')
        link.href=URL.createObjectURL(new Blob([vector],{type:'image/svg+xml;charset=utf-8'}))
        link.download='DPPD-'+String(position+1).padStart(2,'0')+'-'+one('strong',chart).textContent.replace(/[\\/:*?"<>|]/g,'-')+'.svg'
        link.click()
        setTimeout(()=>URL.revokeObjectURL(link.href),1500)
    }
    one('#close').onclick=()=>dialog.close()
    dialog.onclose=release
    dialog.onclick=e=>{if(e.target===dialog)dialog.close()}
    stage.onpointerdown=e=>{
        dragging=[e.clientX,e.clientY,stage.scrollLeft,stage.scrollTop]
        stage.setPointerCapture(e.pointerId)
    }
    stage.onpointermove=e=>{
        if(dragging)stage.scrollTo(dragging[2]+dragging[0]-e.clientX,dragging[3]+dragging[1]-e.clientY)
    }
    stage.onlostpointercapture=()=>dragging=null
    addEventListener('keydown',e=>{
        if(dialog.open) {
            const control={ArrowLeft:'prev',ArrowRight:'next','+':'in','=':'in','-':'out','0':'fit'}[e.key]
            if(control && !e.ctrlKey && !e.metaKey){e.preventDefault();one('#'+control).click()}
        } else if(e.key==='/' && e.target!==input && !e.ctrlKey && !e.metaKey) {
            e.preventDefault()
            if(innerWidth<=940)body.classList.add('drawer')
            input.focus()
        } else if(e.key==='Escape') {
            body.classList.remove('drawer')
            input.value=''
            input.oninput()
            input.blur()
        }
    })
    progress()
}

const css = `
*{box-sizing:border-box}
:root{--ink:#122e3a;--teal:#00695d;--line:#d9e4e6;--muted:#516978;--side:276px;--bar:62px;--mono:Consolas,monospace}
body{margin:0;background:#f6f8fa;color:var(--ink);font:16px/1.88 "Microsoft YaHei","PingFang SC",system-ui,sans-serif;overflow-wrap:anywhere}
[hidden]{display:none!important}a{color:var(--teal);text-decoration:none}a:hover{text-decoration:underline;text-underline-offset:4px}
button,input{font:inherit;color:inherit}button{background:none;border:0;cursor:pointer;font-size:14px;padding:6px 12px;border-radius:7px}
button:hover{background:#eaf3f3}button:focus-visible,a:focus-visible,input:focus-visible{outline:3px solid #dfa449;outline-offset:2px}
header{position:fixed;z-index:4;top:0;left:0;right:0;height:var(--bar);background:#fff;border-bottom:1px solid var(--line);display:flex;align-items:center;padding:0 24px;gap:16px}
.brand{display:flex;align-items:center;gap:9px;font-size:19px;letter-spacing:1px;font-weight:800;color:var(--ink);min-width:calc(var(--side) - 28px)}
.brand small{font-size:13px;letter-spacing:0;color:var(--muted);font-weight:500;border-left:1px solid var(--line);padding-left:12px}
.tabs{border-radius:9px;background:#edf2f4;padding:3px;display:flex}
.tabs button{padding:4px 17px;font-weight:600;color:var(--muted);line-height:1.8}
.tabs [aria-pressed=true]{background:white;color:var(--teal);box-shadow:0 1px 4px #1837461b}
#local{margin-left:auto;border:1px solid var(--line);color:var(--muted);padding:3px 12px;font-size:13px}
#progress{position:absolute;bottom:-1px;left:0;background:#099782;height:2px}
#menu,#shade{display:none}
aside{position:fixed;top:var(--bar);bottom:0;left:0;width:var(--side);background:#fff;border-right:1px solid var(--line);padding:18px 15px 24px;overflow:auto;scrollbar-width:thin;z-index:3}
#filter{background:#f4f7f8;width:100%;font-size:14px;padding:8px 12px;border-radius:8px;border:1px solid var(--line);line-height:1.6;margin-bottom:8px}
nav{font-size:13px;line-height:1.6}nav a{display:flex;align-items:baseline;gap:8px;border-radius:6px;padding:6px 10px;color:var(--muted)}
nav .major{font-size:15px;color:var(--ink);font-weight:700;margin-top:10px}
nav a:hover,nav a.active{background:#e6f4f0;color:var(--teal);text-decoration:none}
.secnum,.tag{font:600 .91em var(--mono);color:var(--teal);letter-spacing:.01em}
nav .secnum{min-width:28px}nav .minor .secnum{color:#678193;font-weight:400}#empty{font-size:14px}
main{margin-left:var(--side);padding:calc(var(--bar) + 28px) clamp(18px,4vw,80px) 72px}
.page{max-width:1020px;margin:0 auto}
.hero{display:flex;position:relative;align-items:center;justify-content:space-between;gap:8px;padding:34px 38px;color:#f8fffd;background:linear-gradient(107deg,#103345,#093d42 88%);border-radius:16px;overflow:hidden}
.hero:before{content:"";position:absolute;inset:0;background:radial-gradient(#b4f3e01c 1px,transparent 1.3px);background-size:18px 18px;mask-image:linear-gradient(to right,transparent,#000)}
.hero>div,.hero svg{position:relative}
.hero svg{max-width:32%;width:244px;flex-shrink:0}
h1{font:700 clamp(29px,3.2vw,43px)/1.35 "Microsoft YaHei","PingFang SC",sans-serif;margin:13px 0;letter-spacing:-.03em}
.kicker{color:#89e9d1;letter-spacing:.13em;font:600 13px var(--mono)}
.meta{font-size:13px;color:#d4e9eb;line-height:2}.meta strong{font-weight:500}.meta a{color:#9aefdb}.meta code{background:none;color:inherit;padding:0}
.jump{display:flex;gap:10px 24px;flex-wrap:wrap;margin-top:22px}
.jump a{font-size:14px;color:white;border-bottom:1px solid #6fc2ac;padding-bottom:2px;line-height:1.6}
article{background:#fff;margin-top:18px;border:1px solid var(--line);border-radius:16px;padding:16px clamp(20px,3.3vw,52px) 44px}
.intro>p{font-size:17px}.index{background:#f4f8f8;padding:9px 16px;border-radius:8px;font-size:15px}
summary{cursor:pointer;font-weight:600;color:var(--teal)}
.summary{display:grid;grid-template-columns:1fr 1fr;gap:8px}
.summary a{background:white;border:1px solid var(--line);padding:8px 12px;border-radius:6px}
.summary span{display:block;color:var(--muted);font-size:13px}
h2,h3,figure{scroll-margin-top:calc(var(--bar) + 22px)}
h2,h3{line-height:1.5;letter-spacing:-.01em}
h2{margin:48px 0 20px;border-top:1px solid var(--line);padding-top:34px;font-size:26px}
h2 .secnum{display:inline-block;background:#103d42;font:600 17px/35px var(--mono);width:36px;text-align:center;color:#a1efda;border-radius:8px;margin-right:14px;vertical-align:3px}
h3{font-size:20px;margin:34px 0 14px}h3 .secnum{margin-right:11px}
p,ul,ol{margin:14px 0}li{margin:6px 0}ol,ul{padding-left:1.35em}li::marker{color:var(--teal)}
article p:has(>a:first-child):has(>a:nth-child(2)){font-size:14px;color:#647e8b}
code{background:#edf4f5;padding:2px 5px;color:#175264;border-radius:4px;font: .93em/1.65 var(--mono)}
pre{overflow:auto;border-radius:10px;background:#132f3d;color:#e3f5f5;padding:16px 20px;font:14px/1.8 var(--mono)}
pre code{background:none;color:inherit;padding:0}
.tablewrap{overflow:auto;margin:18px 0}
table{border:1px solid var(--line);border-spacing:0;border-radius:9px;width:100%;overflow:hidden;font-size:14px;line-height:1.8;min-width:560px}
th,td{padding:11px 14px;vertical-align:top;text-align:left;overflow-wrap:normal}th{background:#edf5f4;color:#1b4a49}
td{border-top:1px solid var(--line)}td:first-child{min-width:128px;font-weight:600}td code{overflow-wrap:anywhere}
hr{border:0;border-top:1px solid var(--line);margin:38px 0}
figure{margin:24px 0;border:1px solid #cfdee1;border-radius:12px;overflow:hidden;background:#fff;cursor:zoom-in}
figcaption{display:flex;align-items:center;gap:10px;border-bottom:1px solid #e6edef;padding:10px 15px;background:#f7fafb;font-size:15px;line-height:1.6}
.tag{white-space:nowrap;color:#016858;font-size:13px}
.expand{margin-left:auto;white-space:nowrap;border:1px solid var(--line);background:white;font-size:13px;padding:4px 10px;color:var(--teal)}
.canvas{display:flex;align-items:center;justify-content:center;min-height:116px;padding:23px 14px;cursor:zoom-in}
.canvas svg{display:block;max-width:100%!important;height:auto;width:auto;max-height:820px}
.context,.atlas{display:none}.gallery .hero{display:none}
.gallery .atlas{display:block;margin:0 0 24px}.atlas h1{margin:0}.atlas p{color:var(--muted);margin:6px 0}
.gallery article{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));background:none;border:0;padding:0;gap:18px}
.gallery article>:not(figure){display:none}.gallery figure{margin:0;display:flex;flex-direction:column;transition:box-shadow .15s}
.gallery figure:hover{box-shadow:0 5px 22px #0d40421a}
.gallery .canvas{height:280px;min-height:0;margin:auto 0}
.gallery .canvas svg{max-height:100%}
.gallery .overview{grid-column:1/-1}
.overview .canvas{height:auto;padding:10px}
.overview .canvas svg{width:100%;max-height:none}
.gallery .context{display:block;font-size:13px;color:var(--teal);white-space:nowrap;margin-left:auto}
.gallery .expand{position:absolute;width:1px;height:1px;padding:0;clip-path:inset(100%)}
.gallery figure:focus-within{outline:2px solid var(--teal)}
dialog{color:var(--ink);width:96vw;height:94vh;padding:0;border:none;border-radius:14px;overflow:hidden;background:#fff}
dialog::backdrop{background:#071f2ed9}body:has(dialog[open]){overflow:hidden}
dialog[open]{display:flex;flex-direction:column}
.toolbar{display:flex;align-items:center;gap:4px;flex-wrap:wrap;padding:10px 16px;background:#f3f8f8;border-bottom:1px solid var(--line)}
.toolbar button{border:1px solid var(--line);background:white;padding:3px 10px;line-height:1.8}
.toolbar button:hover{border-color:var(--teal)}#caption{margin-right:auto;font-size:15px}#scale{font:14px var(--mono);width:48px;text-align:center}
#cases,.choices{display:flex;align-items:center;gap:6px}
#cases{padding:6px 16px;border-bottom:1px solid var(--line);font-size:14px;line-height:1.6;flex-wrap:wrap;color:var(--muted)}
#cases button{white-space:nowrap;font-size:13px;padding:4px 10px;color:var(--teal);font-weight:600}
#cases [aria-pressed=true]{background:#10463f;color:white}
#caseInfo{flex:1;min-width:min(100%,300px);margin-left:6px}
.stage #dppd-overview .focus{stroke:#cf510f;stroke-width:6}
.stage{flex:1;overflow:auto;touch-action:none;cursor:grab;user-select:none;padding:16px;display:grid;align-items:center;justify-items:safe center}
.stage svg{max-width:none!important;max-height:none;display:block}.stage:active{cursor:grabbing}
@media(max-width:1100px){.hero{padding:27px}.hero svg{max-width:23%}.gallery article{grid-template-columns:1fr}.toolbar strong{width:100%}}
@media(max-width:940px){main{margin-left:0}aside{transform:translateX(-100%)}.drawer aside{transform:none}.drawer #shade{position:fixed;display:block;inset:0;background:#091e2a7d;z-index:2}#menu{display:block}.brand{min-width:0}.tabs{margin-left:auto}#local{margin-left:0}.gallery article{grid-template-columns:repeat(2,minmax(0,1fr))}}
@media(max-width:700px){:root{--bar:54px}main{padding:66px 10px 40px}header{padding:0 8px;gap:6px}.brand{font-size:14px;gap:5px}.brand small,.hero svg{display:none}
#cases{padding:6px;font-size:12px;gap:3px}#cases button{padding:3px 6px;font-size:12px}#caseInfo{min-width:60%}
#menu,.tabs button,#local{padding:4px 8px;font-size:12px}.hero{padding:22px 19px}.jump{margin-top:15px;gap:10px}.jump a{font-size:13px}
article{padding:8px 15px 24px;margin-top:12px;font-size:15px}.intro>p{font-size:15px}.summary,.gallery article{grid-template-columns:1fr}
h1{font-size:26px}h2{font-size:23px}h3{font-size:18px}figcaption{font-size:13px;gap:7px;padding:9px}.expand{padding:4px 7px;font-size:12px}
.canvas{padding:10px 6px}.toolbar{padding:6px;gap:3px}.toolbar button{padding:3px 7px;font-size:13px}#scale{width:40px}#caption{font-size:13px}}
@media(max-width:380px){.tabs button,#menu,#local{padding-inline:5px}.brand svg{display:none}}
@media print{header,aside,.hero svg,.jump,.index,button,.atlas,dialog{display:none!important}main,article{margin:0;padding:0;border:0}.hero{background:white;color:var(--ink);padding:0}
.kicker,.meta,.meta a{color:#184957}h2{break-before:page}h3{break-after:avoid}figure,pre,tr{break-inside:avoid}.canvas svg{max-height:80vh}table{min-width:0}pre{white-space:pre-wrap}a{color:inherit}}
`

function template(data) {
    const shortTitle = data.title.replace(/（第二版）$/, '')
    return `<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta name="referrer" content="no-referrer">
<title>${data.title} · 离线图册</title>
<style>${css}</style>
</head>
<body id="top">
<header>
  <button id="menu" aria-label="切换章节目录">☰</button>
  <a href="#top" class="brand">
    <svg width="27" height="30" viewBox="0 0 30 30" aria-hidden="true">
      <path d="M2 9 15 2 28 9 15 16Z" fill="#087765"/>
      <path d="M2 15 15 22 28 15M2 21 15 28 28 21" fill="none" stroke="#183948" stroke-width="3"/>
    </svg>DPPD <small>架构手册</small>
  </a>
  <div class="tabs">
    <button id="overview" aria-haspopup="dialog" title="打开三大子系统交互总图">总图 ↗</button>
    <button data-mode="read" aria-pressed="true">正文</button>
    <button data-mode="gallery" aria-pressed="false">图集 ${data.count}</button>
  </div>
  <button id="local" aria-pressed="false" title="在仓库本地路径和固定版本的 GitHub 链接之间切换">源码 · 本地</button>
  <div id="progress"></div>
</header>
<div id="shade"></div>
<aside>
  <input id="filter" type="search" aria-label="搜索章节全文" placeholder="搜索章节或函数名      /">
  <nav aria-label="章节目录">${data.toc}</nav>
  <p id="empty" hidden>未匹配到章节，试试 ARP 或 COUNT。</p>
</aside>
<main>
<div class="page">
  <div class="hero"><div>
    <div class="kicker">DPDK DATAPLANE　 /　 VOL. 02</div>
    <h1>${shortTitle}</h1>
    <div class="meta">${data.meta}</div>
    <div class="jump">
      <a href="#figure-1">三大子系统总图 ↓</a>
      <a href="#6-跨子系统走读">规则与首包走读 ↓</a>
      <a href="#7-故障定位与验证">故障定位 ↓</a>
    </div>
  </div>
  <svg viewBox="0 0 244 198" aria-hidden="true">
    <defs>
      <path id="layer" d="M21 48 116 6 Q122 3 128 6 L223 48 Q230 51 223 54 L128 96 Q122 99 116 96 L21 54 Q14 51 21 48Z"/>
    </defs>
    <g fill="none" stroke="#79d5c7" stroke-dasharray="3 5">
      <path d="M20 50V145M224 50V145M122 6V190"/>
    </g>
    <use href="#layer" y="92" fill="#0c5558" stroke="#5fc2b4"/>
    <use href="#layer" y="46" fill="#156763" stroke="#6de0c3"/>
    <use href="#layer" fill="#148273" stroke="#a9f4d7"/>
    <g font-size="15" fill="#effffa" font-weight="bold" text-anchor="middle">
      <text x="122" y="56">管理面</text><text x="122" y="128">控制面</text><text x="122" y="174">数据面</text>
    </g>
    <g fill="#ffc969"><circle cx="20" cy="51" r="4"/><circle cx="224" cy="97" r="4"/><circle cx="122" cy="190" r="4"/></g>
  </svg>
  </div>
  <div class="atlas"><h1>架构图集</h1><p>点击图表放大，拖动平移。方向键切换，按 0 适应窗口，Esc 返回。</p></div>
  <article>${data.body}</article>
</div>
</main>
<dialog aria-labelledby="caption">
  <div class="toolbar">
    <strong id="caption" aria-live="polite"></strong>
    <button id="prev" aria-label="上一图">←</button><button id="next" aria-label="下一图">→</button>
    <button id="out" aria-label="缩小">−</button><span id="scale"></span><button id="in" aria-label="放大">＋</button>
    <button id="fit">适应</button><button id="download" title="保存独立 SVG 矢量图">导出 SVG</button><button id="close">关闭</button>
  </div>
  <div id="cases" hidden>
    <div class="choices" role="group" aria-label="总图案例"><button id="allCases">全图</button></div>
    <span id="caseInfo" aria-live="polite"></span><button id="caseJump" hidden></button>
  </div>
  <div class="stage"></div>
</dialog>
<script>(${reader.toString()})()</script>
</body>
</html>
`
}

async function generate() {
    for (const [,ref] of md.matchAll(/\]\(([^)]+)\)/g)) {
        if (ref.startsWith('#') || ref.startsWith('https:')) continue
        const [part,hash]=ref.split('#')
        if (part === name + '.html') continue
        const file = path.resolve(__dirname,part)
        if (!file.startsWith(root+path.sep) || !fs.existsSync(file)) throw Error('链接目标不存在 '+ref)
        if (hash?.startsWith('L') && !fs.readFileSync(file,'utf8').split(/\r?\n/)[Number(hash.slice(1))-1]?.trim())
            throw Error('源码行不存在 '+ref)
    }
    const data = await render()
    fs.writeFileSync(target, template(data))
    console.log('已生成',target, data.count, '幅可缩放图')
}
generate().catch(error=>{console.error(error);process.exitCode=1})
