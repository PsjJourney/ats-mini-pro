/* Real Web assets + a local mock device. No stream URLs are fetched.
   Usage: node firmware/tests/web_radio_test.cjs [Chrome executable] */
const http = require('node:http');
const fs = require('node:fs');
const path = require('node:path');
const os = require('node:os');
const {spawn} = require('node:child_process');
const assert = require('node:assert/strict');
const dataDir = path.resolve(__dirname, '../data');
const outDir = path.resolve(__dirname, '../build/tests');
const delay = ms => new Promise(r => setTimeout(r, ms));
const requests = [], errors = [];
const catalog = Array.from({length:24}, (_,i) => ({index:i,name:i ? `测试电台 ${i}` : '<测试 & 电台>',group:0,favorite:false,builtin:true,sourceCount:i===0?2:1,url:`https://example.invalid/${i}`}));
let offline = false, failList = false, holdExit = false, failCatalog = false, generation = 0;
const state = {firmware:'mock-v2',frequency:10300,frequencyDisplay:'103.00 MHz',mode:'FM',band:'VHF',bandMin:6400,bandMax:10800,step:10,bandwidth:'Auto',volume:18,rssi:42,snr:25,agc:'Auto',squelch:0,bfo:0,stationName:'模拟普通收音',wifiStatus:2};
const radio = state.radio = {version:2,mode:'analog',playState:0,currentStation:-1,lastSuccessfulStation:-1,station:'',title:'',url:'',volume:18,muted:false,favorite:false,stopping:false,exiting:false,pending:false,retry:0,catalogRevision:0,requested:0,completed:0,commandError:'',errorCode:'',uptime:1,catalogEditable:true,customCount:0,customLimit:32};
Object.assign(radio,{categoryEditable:false,customCategoryCount:0,customCategoryLimit:0});
const snapshot = () => {radio.uptime++;radio.customCount=catalog.filter(s=>!s.builtin).length;state.radioActive = radio.mode==='network' && radio.playState!==0;return structuredClone(state);};
const server = http.createServer(async(req,res)=>{
  try {
    const url = new URL(req.url,'http://localhost');
    const reply = (value, code=200) => {res.writeHead(code,{'Content-Type':'application/json'});res.end(JSON.stringify(value));};
    if(url.pathname.startsWith('/api/')) {
      if(offline) return reply({error:'offline'},503);
      let body=''; for await(const chunk of req) body+=chunk;
      const p = req.method==='POST' ? new URLSearchParams(body) : url.searchParams;
      if(url.pathname==='/api/status') return reply(snapshot());
      if(url.pathname==='/api/memory') return reply([]);
      if(url.pathname==='/api/radio') {
        const action=p.get('action');
        if(action==='categories') return reply([{index:-2,name:'全部',custom:false,count:catalog.length},{index:-1,name:'收藏',custom:false,count:catalog.filter(s=>s.favorite).length},{index:-3,name:'最近',custom:false,count:catalog.filter(s=>s.index===radio.lastSuccessfulStation).length}]);
        if(action==='list') return failList ? reply({error:'模拟列表故障'},500) : reply(p.get('category')==='-3'?catalog.filter(s=>s.index===radio.lastSuccessfulStation):catalog);
        requests.push({method:req.method,action,...Object.fromEntries(p)});
        assert.equal(req.method,'POST');
        if(action==='import') {
          if(failCatalog)return reply({error:'模拟存储失败'},503);
          const lines=String(p.get('lines')||'');
          let added=0,duplicates=0,invalid=0,overflow=0;
          const customCount=()=>catalog.filter(s=>!s.builtin).length;
          for(const raw of lines.split(/\r?\n/)) {
            const line=raw.trim();
            if(!line||line.startsWith('#'))continue;
            let name='',url=line;
            const sep=line.search(/[,|\t]/);
            if(sep>=0){name=line.slice(0,sep).trim();url=line.slice(sep+1).trim();}
            let ok=true;
            try{const u=new URL(url);if(!['http:','https:'].includes(u.protocol)||/[\s\\@]/.test(url))ok=false;if(!name)name=u.hostname.replace(/^www\./,'');}catch{ok=false;}
            if(!ok||!name||new TextEncoder().encode(name).length>=96){invalid++;continue;}
            if(catalog.some(s=>s.url===url)){duplicates++;continue;}
            if(customCount()>=32){overflow++;continue;}
            const index=Math.max(23,...catalog.map(s=>s.index))+1;
            catalog.push({index,name,url,group:0,favorite:false,builtin:false});
            added++;
          }
          if(added)radio.catalogRevision++;
          return reply({added,duplicates,invalid,overflow,errors:[]});
        }
        if(action==='remove'&&p.get('items')) {
          if(failCatalog)return reply({error:'模拟存储失败'},503);
          let removed=0,stale=0;
          for(const raw of String(p.get('items')).split(/\r?\n/)) {
            const line=raw.trim();if(!line)continue;
            const tab=line.indexOf('\t');if(tab<=0){stale++;continue;}
            const index=+line.slice(0,tab);const url=line.slice(tab+1).trim();
            const position=catalog.findIndex(s=>s.index===index&&s.url===url);
            if(position<0){stale++;continue;}
            const [entry]=catalog.splice(position,1);
            removed++;
            if(radio.currentStation===entry.index){radio.currentStation=-1;radio.station='';radio.favorite=false;}
            if(radio.lastSuccessfulStation===entry.index)radio.lastSuccessfulStation=-1;
          }
          if(!removed)return reply({error:'列表已变化，请刷新后重试'},409);
          radio.catalogRevision++;
          return reply({removed,stale});
        }
        if(action==='add'||action==='remove') {
          if(failCatalog)return reply({error:'模拟存储失败'},503);
          if(action==='add') {
            if(catalog.some(s=>s.url===p.get('url')))return reply({error:'该地址已在列表中'},409);
            const index=Math.max(23,...catalog.map(s=>s.index))+1;
            catalog.push({index,name:p.get('name'),url:p.get('url'),group:0,favorite:false,builtin:false});
          } else {
            const position=catalog.findIndex(s=>s.index===+p.get('index') && s.url===p.get('url'));
            if(position<0)return reply({error:'列表已变化，请刷新后重试'},409);
            const [removed]=catalog.splice(position,1);
            if(radio.currentStation===removed.index){radio.currentStation=-1;radio.station='';radio.favorite=false;}
            if(radio.lastSuccessfulStation===removed.index)radio.lastSuccessfulStation=-1;
          }
          radio.catalogRevision++;return reply(snapshot());
        }
        const serial=++radio.requested;
        if(action==='favorite') {catalog.find(s=>s.index===+p.get('index')).favorite=p.get('value')==='1';radio.favorite=catalog.find(s=>s.index===radio.currentStation)?.favorite||false;radio.catalogRevision++;radio.completed=serial;return reply(snapshot());}
        if(action==='play'||action==='resume') {
          const index=p.has('index')?+p.get('index'):action==='resume'?radio.currentStation:-1;
          radio.mode='network';radio.pending=true;radio.stopping=false;radio.exiting=false;
          const ticket=++generation;
          const entry=catalog.find(s=>s.index===index);
          setTimeout(()=>{if(ticket!==generation)return;Object.assign(radio,{currentStation:index,station:entry?.name||'',url:p.get('url')||entry?.url||radio.url,playState:1,pending:false,completed:serial,favorite:entry?.favorite||false});},80);
          setTimeout(()=>{if(ticket!==generation)return;radio.playState=2;radio.lastSuccessfulStation=index;radio.catalogRevision++;},260);
        } else if(action==='exit'||action==='stop') {
          generation++;radio.pending=true;radio.stopping=true;radio.exiting=action==='exit';
          if(!holdExit || action==='stop') setTimeout(()=>{Object.assign(radio,{mode:action==='exit'?'analog':'network',pending:false,stopping:false,exiting:false,playState:0,completed:serial});if(action==='exit'){radio.volume=state.volume=18;}},300);
        } else if(action==='volume') {radio.volume=state.volume=+p.get('value');radio.muted=false;radio.completed=serial;}
        else if(action==='mute') {radio.muted=p.get('value')==='1';radio.completed=serial;}
        else throw Error('Unexpected radio action '+action);
        return reply(snapshot(),202);
      }
      requests.push({path:url.pathname,...Object.fromEntries(p)});
      if(url.pathname==='/api/tune')state.frequency=+p.get('freq');
      return reply(snapshot());
    }
    const file = path.join(dataDir, path.basename(url.pathname==='/'?'index.html':url.pathname));
    if(!fs.existsSync(file)){res.writeHead(404);res.end();return;}
    const type={'.html':'text/html','.js':'text/javascript','.css':'text/css'}[path.extname(file)]||'application/octet-stream';
    res.writeHead(200,{'Content-Type':type+'; charset=utf-8'});res.end(fs.readFileSync(file));
  } catch(e) {errors.push(String(e));res.writeHead(500);res.end();}
});
(async()=>{
  fs.mkdirSync(outDir,{recursive:true});
  await new Promise(r=>server.listen(0,'127.0.0.1',r));
  const profile=fs.mkdtempSync(path.join(os.tmpdir(),'ats-web-test-'));
  const chrome=spawn(process.argv[2]||'C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe',['--headless=new','--remote-debugging-port=0',`--user-data-dir=${profile}`,'--no-first-run','--no-default-browser-check','about:blank'],{windowsHide:true,stdio:'ignore'});
  let socket, send;
  try {
    let port;
    for(let i=0;i<100;i++){try{port=fs.readFileSync(path.join(profile,'DevToolsActivePort'),'utf8').split('\n')[0];break;}catch{await delay(100);}}
    assert.ok(port,'Chrome starts');
    const targets=await(await fetch(`http://127.0.0.1:${port}/json`)).json();
    socket=new WebSocket(targets.find(t=>t.type==='page').webSocketDebuggerUrl);
    await new Promise(r=>socket.addEventListener('open',r,{once:true}));
    let sequence=0;const pending=new Map();
    socket.addEventListener('message',e=>{const m=JSON.parse(e.data);if(m.id){const p=pending.get(m.id);pending.delete(m.id);m.error?p.reject(m.error):p.resolve(m.result);}if(m.method==='Runtime.exceptionThrown')errors.push(JSON.stringify(m.params.exceptionDetails));});
    send=(method,params={})=>new Promise((resolve,reject)=>{const id=++sequence;pending.set(id,{resolve,reject});socket.send(JSON.stringify({id,method,params}));});
    const evaluate=async(expression)=>{const result=await send('Runtime.evaluate',{expression,returnByValue:true,awaitPromise:true,userGesture:true});if(result.exceptionDetails)throw Error(JSON.stringify(result.exceptionDetails));return result.result.value;};
    const check=async(expression,label)=>{assert.ok(await evaluate(expression),label);console.log('PASS '+label);};
    const click=id=>evaluate(`document.getElementById(${JSON.stringify(id)}).click()`);
    const waitFor=async expression=>{for(let i=0;i<100;i++){if(await evaluate(expression))return;await delay(100);}throw Error('Timed out: '+expression);};
    const refresh=async()=>{await evaluate('schedulePoll(0)');await delay(200);};
    await send('Page.enable');await send('Runtime.enable');await send('Network.enable');
    await send('Network.setBlockedURLs',{urls:['https://*','http://fonts.*']});
    await send('Emulation.setDeviceMetricsOverride',{width:1280,height:900,deviceScaleFactor:1,mobile:false});
    await send('Page.navigate',{url:`http://127.0.0.1:${server.address().port}/`});
    await waitFor("document.getElementById('connection-text')?.textContent==='已连接'");
    await check("document.querySelectorAll('#band-choices button').length===28 && document.querySelectorAll('.readouts>div').length===8 && !!document.querySelector('#spectrum') && !!document.querySelector('#history') && !!document.querySelector('#memory-list')",'rich analog dashboard retained');
    await click('source-network');await waitFor("document.querySelectorAll('#net-list li').length===24");
    assert.equal(requests.length,0,'browsing never sends playback');console.log('PASS browsing does not play');
    await check("document.querySelector('#net-list small').textContent.includes('2 条线路，失败自动切换')",'multiple sources shown in one station row');
    await evaluate("document.body.dispatchEvent(new KeyboardEvent('keydown',{key:'ArrowRight',bubbles:true}));document.body.dispatchEvent(new KeyboardEvent('keydown',{key:'ArrowUp',bubbles:true}))");await delay(350);assert.equal(requests.length,0);console.log('PASS network browsing blocks analog shortcuts');
    await check("document.querySelector('#net-list strong').textContent==='<测试 & 电台>' && !document.querySelector('#net-list strong').children.length",'station text escaped');
    await check("[...document.querySelectorAll('#net-filters button')].map(b=>b.textContent).join('|')==='全部 (24)|收藏 (0)|最近 (0)'",'flat filters show counts');
    await evaluate("document.querySelector('#net-filters [data-filter=\\'-3\\']').click()");await waitFor("document.querySelector('#net-list').textContent.includes('还没有成功播放记录')");console.log('PASS recent filter empty state');
    await evaluate("document.querySelector('#net-filters [data-filter=\\'-2\\']').click()");await waitFor("document.querySelectorAll('#net-list li').length===24");console.log('PASS all filter restores flat list');
    await evaluate("document.querySelector('[data-key=fav-0]').click()");await waitFor("document.querySelector('[data-key=fav-0]').getAttribute('aria-pressed')==='true'");assert.equal(radio.playState,0);
    await waitFor("document.querySelector('#net-filters [data-filter=\\'-1\\']').textContent==='收藏 (1)'");
    await evaluate("document.querySelector('#net-filters [data-filter=\\'-1\\']').click()");await waitFor("document.querySelectorAll('#net-list li').length===1");
    await check("document.querySelector('#net-list strong').textContent==='<测试 & 电台>'",'favourites filter shows only favourites');
    await evaluate("document.querySelector('#net-filters [data-filter=\\'-2\\']').click()");await waitFor("document.querySelectorAll('#net-list li').length===24");
    await evaluate("document.querySelector('[data-key=play-1]').click();document.querySelector('#net-main').click()");await delay(600);await refresh();assert.equal(radio.playState,0);console.log('PASS cancel before play response prevents late playback');
    await evaluate("document.querySelector('[data-key=play-0]').click()");await waitFor("document.querySelector('#net-state').textContent.startsWith('播放中')");
    const plays=requests.filter(r=>r.action==='play').length;await evaluate("document.querySelector('[data-key=play-0]').click()");await delay(100);assert.equal(requests.filter(r=>r.action==='play').length,plays);console.log('PASS same station does not reconnect');
    await click('net-mute');await waitFor("document.querySelector('#net-mute').getAttribute('aria-pressed')==='true'");
    await click('net-volume-up');await waitFor("document.querySelector('#net-volume-value').textContent==='19' && document.querySelector('#net-mute').getAttribute('aria-pressed')==='false'");console.log('PASS volume and independent mute');
    await evaluate("document.querySelector('#net-volume-up').click();document.querySelector('#net-mute').click()");await delay(500);await refresh();assert.equal(radio.muted,true);assert.equal(radio.volume,19);console.log('PASS mute cancels unsent slider value');
    await click('net-mute');await waitFor("document.querySelector('#net-mute').getAttribute('aria-pressed')==='false'");
    await click('net-main');await waitFor("document.querySelector('#net-state').textContent==='已停止'");assert.equal(radio.mode,'network');console.log('PASS stop retains network mode');
    await click('net-main');await waitFor("document.querySelector('#net-state').textContent.startsWith('播放中')");
    await check("document.getElementById('source-analog').click(),document.querySelector('#source-analog').textContent==='切换中…' && document.querySelector('#tune-up').disabled && !document.querySelector('#net-exit-dialog').open",'one-click exit waits for acknowledgement');
    await waitFor("!document.querySelector('#tune-up').disabled");assert.equal(radio.mode,'analog');assert.equal(state.volume,18);
    await evaluate("document.querySelector('#tune-input').value='97.4';document.querySelector('#tune-form').dispatchEvent(new Event('submit',{cancelable:true}))");await waitFor("document.querySelector('#frequency-value').dataset.value==='97.40'");console.log('PASS analog tuning after restoration');
    await click('source-network');await evaluate("document.querySelector('[data-key=play-1]').click();document.querySelector('#source-analog').click()");await waitFor("!document.querySelector('#tune-up').disabled");await delay(500);assert.equal(radio.mode,'analog');assert.equal(radio.playState,0);console.log('PASS immediate play then analog cancels late playback');
    Object.assign(radio,{mode:'network',playState:2,currentStation:2,station:catalog[2].name,volume:27,muted:true});await refresh();await waitFor("document.body.dataset.source==='network' && document.querySelector('#net-volume-value').textContent==='27' && document.querySelector('#net-mute').getAttribute('aria-pressed')==='true'");console.log('PASS device-side changes synchronize');
    await send('Emulation.setDeviceMetricsOverride',{width:320,height:780,deviceScaleFactor:1,mobile:false});await delay(200);
    await check("document.documentElement.scrollWidth<=320 && document.querySelector('#network-deck').scrollWidth<=document.querySelector('#network-deck').clientWidth",'network page fits 320px');
    await evaluate("document.querySelector('#network-deck').scrollTop=10000");await delay(200);await check("!document.querySelector('#net-mini').hidden",'mobile player remains accessible at list bottom');
    await click('net-back');await check("document.querySelector('#network-deck').scrollTop===0",'final Back returns to player');
    let shot=await send('Page.captureScreenshot',{format:'png'});fs.writeFileSync(path.join(outDir,'web-radio-mobile.png'),Buffer.from(shot.data,'base64'));
    await click('source-analog');await waitFor("!document.querySelector('#tune-up').disabled");await check("document.documentElement.scrollWidth<=320",'analog page fits 320px');
    await send('Emulation.setDeviceMetricsOverride',{width:1280,height:900,deviceScaleFactor:1,mobile:false});await delay(200);
    shot=await send('Page.captureScreenshot',{format:'png'});fs.writeFileSync(path.join(outDir,'web-radio-analog.png'),Buffer.from(shot.data,'base64'));
    await click('source-network');await evaluate("document.querySelector('[data-key=play-0]').click()");await waitFor("document.querySelector('#net-state').textContent.startsWith('播放中')");
    shot=await send('Page.captureScreenshot',{format:'png'});fs.writeFileSync(path.join(outDir,'web-radio-desktop.png'),Buffer.from(shot.data,'base64'));
    holdExit=true;await click('source-analog');await waitFor("!document.querySelector('#source-retry').hidden");await check("document.querySelector('#tune-up').disabled",'exit timeout never falsely unlocks analog');holdExit=false;await click('source-retry');await waitFor("!document.querySelector('#tune-up').disabled");console.log('PASS failed exit retries');
    offline=true;await refresh();await check("document.querySelector('#source-analog').disabled",'offline cannot switch device');const before=requests.length;offline=false;await refresh();assert.equal(requests.length,before);console.log('PASS reconnect does not replay mutations');
    failList=true;radio.catalogRevision++;await click('source-network');await waitFor("!document.querySelector('#net-list-error').hidden");failList=false;await click('net-reload');await waitFor("document.querySelector('#net-list-error').hidden");console.log('PASS catalog failure retry');
    await click('net-more');await click('net-custom-open');await evaluate("document.querySelector('#net-url').value='https://example.invalid/live';document.querySelector('#net-custom-form').dispatchEvent(new Event('submit',{cancelable:true}))");await waitFor("document.querySelector('#net-state').textContent.startsWith('播放中')");await check("document.querySelector('#net-favorite').disabled && document.querySelector('#net-station').textContent==='临时电台'",'temporary URL playback is not favoritable');
    const fillAdd=(name,url)=>evaluate(`document.querySelector('#net-add-name').value=${JSON.stringify(name)};document.querySelector('#net-add-url').value=${JSON.stringify(url)}`);
    const submitAdd=()=>evaluate("document.querySelector('#net-add-form').dispatchEvent(new Event('submit',{cancelable:true}))");
    const playbackRequests=()=>requests.filter(r=>['play','resume','stop','exit'].includes(r.action)).length;
    const beforeEditing=playbackRequests();
    await click('net-add');await fillAdd('我的 <新电台>','https://example.invalid/saved');await submitAdd();
    await waitFor("!document.querySelector('#net-add-dialog').open && document.querySelector('#net-list').textContent.includes('我的 <新电台>')");
    assert.equal(playbackRequests(),beforeEditing);assert.equal(catalog.length,25);console.log('PASS add persists without changing playback');
    await click('net-add');await fillAdd('重复','https://example.invalid/saved');const beforeDuplicate=requests.length;await submitAdd();await check("!document.querySelector('#net-add-error').hidden",'duplicate URL explained');assert.equal(requests.length,beforeDuplicate);
    await fillAdd('长'.repeat(32),'https://example.invalid/long');await submitAdd();await check("document.querySelector('#net-add-error').textContent.includes('96')",'UTF-8 name length checked');assert.equal(requests.length,beforeDuplicate);
    await fillAdd('故障后重试','https://example.invalid/retry');failCatalog=true;await submitAdd();await waitFor("!document.querySelector('#net-add-save').disabled");
    await check("document.querySelector('#net-add-dialog').open && document.querySelector('#net-add-name').value==='故障后重试' && !document.querySelector('#net-add-error').hidden",'failed save retains form');assert.equal(catalog.length,25);
    failCatalog=false;await submitAdd();await waitFor("!document.querySelector('#net-add-dialog').open && document.querySelector('[data-key=play-25]')");assert.equal(catalog.length,26);
    await evaluate("document.querySelector('[data-key=play-24]').click()");await waitFor("document.querySelector('#net-station').textContent==='我的 <新电台>' && document.querySelector('#net-state').textContent.startsWith('播放中')");
    await click('net-favorite');await waitFor("document.querySelector('#net-favorite').getAttribute('aria-pressed')==='true'");await click('net-manage');
    await evaluate("document.querySelector('[data-key=delete-24]').click()");await check("document.querySelector('#net-delete-description').textContent.includes('当前播放会继续')",'active deletion explains continued playback');
    await evaluate("document.querySelector('#net-delete-dialog [data-catalog-close]').click()");assert.equal(catalog.length,26);console.log('PASS delete cancellation changes nothing');
    await evaluate("document.querySelector('[data-key=delete-24]').click()");const beforeDelete=playbackRequests();await click('net-delete-confirm');
    await waitFor("!document.querySelector('#net-delete-dialog').open && !document.querySelector('[data-key=delete-24]')");
    assert.equal(radio.playState,2);assert.equal(radio.currentStation,-1);assert.equal(radio.lastSuccessfulStation,-1);assert.equal(playbackRequests(),beforeDelete);await check("document.querySelector('#net-favorite').disabled",'deleted active station becomes temporary');
    await evaluate("document.querySelector('[data-key=delete-0]').click()");await click('net-delete-confirm');await waitFor("!document.querySelector('#net-delete-dialog').open && !document.querySelector('[data-key=delete-0]')");assert.ok(catalog.some(s=>s.index===1));console.log('PASS built-in deletion preserves other station indexes');
    await evaluate("document.querySelector('[data-key=delete-25]').click()");catalog.find(s=>s.index===25).url='https://example.invalid/replaced';radio.catalogRevision++;
    await click('net-delete-confirm');await waitFor("!document.querySelector('#net-delete-confirm').disabled");assert.ok(catalog.some(s=>s.index===25));await check("document.querySelector('#net-delete-dialog').open",'stale deletion cannot remove a replaced station');await evaluate("document.querySelector('#net-delete-dialog [data-catalog-close]').click()");
    catalog.push({index:30,name:'其他客户端新增',url:'https://example.invalid/other',group:0,builtin:false,favorite:false});radio.catalogRevision++;await refresh();await waitFor("document.querySelector('[data-key=delete-30]')");console.log('PASS catalogue changes from another client synchronize');
    await send('Emulation.setDeviceMetricsOverride',{width:320,height:780,deviceScaleFactor:1,mobile:false});await delay(200);
    await check("document.documentElement.scrollWidth<=320 && document.querySelector('#network-deck').scrollWidth<=document.querySelector('#network-deck').clientWidth",'catalogue management fits 320px');
    await click('net-add');await check("document.querySelector('#net-add-dialog').getBoundingClientRect().right<=320",'add dialog fits 320px');
    shot=await send('Page.captureScreenshot',{format:'png'});fs.writeFileSync(path.join(outDir,'web-radio-add-mobile.png'),Buffer.from(shot.data,'base64'));
    await evaluate("document.querySelector('#net-add-dialog [data-catalog-close]').click()");await click('net-back');await check("document.querySelector('#net-manage').getAttribute('aria-pressed')==='false'",'final Back leaves management');
    const flatTransport=playbackRequests();
    await click('net-add');await check("!document.querySelector('#net-add-group') && !document.querySelector('#net-add-group-fields') && document.querySelector('#net-add-dialog').getBoundingClientRect().right<=320",'flat add form has no category fields and fits mobile');
    await fillAdd('扁平列表台','https://example.invalid/flat-a');await submitAdd();await waitFor("!document.querySelector('#net-add-dialog').open && document.querySelector('#net-list').textContent.includes('扁平列表台')");
    assert.equal(requests.filter(r=>r.action==='add').at(-1).groupName,undefined);assert.equal(requests.filter(r=>r.action==='add').at(-1).group,undefined);
    await waitFor("document.querySelector('#net-filters [data-filter=\\'-2\\']').textContent.startsWith('全部 (')");
    await click('net-manage');
    const flatEntry=catalog.find(s=>s.url==='https://example.invalid/flat-a');
    await evaluate(`document.querySelector('[data-key=delete-${flatEntry.index}]').click()`);await click('net-delete-confirm');await waitFor(`!document.querySelector('#net-delete-dialog').open && !document.querySelector('[data-key=delete-${flatEntry.index}]')`);
    assert.equal(playbackRequests(),flatTransport);
    // ---- bulk import ----
    const beforeImport=playbackRequests();
    await click('net-import');
    await waitFor("document.querySelector('#net-import-dialog').open");
    await check("document.querySelector('#net-import-dialog').getBoundingClientRect().right<=320 && document.documentElement.scrollWidth<=320 && document.querySelector('#net-import-help').textContent.includes('还可导入')",'import dialog fits 320px with capacity hint');
    await evaluate("document.querySelector('#net-import-text').value='批量台 A,https://example.invalid/bulk-a\\n批量台 B|https://example.invalid/bulk-b\\nhttps://example.invalid/bulk-c\\n# 注释行\\nhttps://example.invalid/bulk-a\\n无效行'");
    await evaluate("document.querySelector('#net-import-form').dispatchEvent(new Event('submit',{cancelable:true}))");
    await waitFor("!document.querySelector('#net-import-dialog').open && document.querySelector('#net-list').textContent.includes('批量台 A')");
    assert.equal(catalog.length,28);
    const importReq=requests.filter(r=>r.action==='import').at(-1);
    assert.ok(importReq.lines.includes('批量台 A,https://example.invalid/bulk-a')&&importReq.lines.includes('https://example.invalid/bulk-c'));
    await waitFor("document.querySelector('#status-message').textContent.includes('已导入 3 个电台')&&document.querySelector('#status-message').textContent.includes('1 行无效')");
    assert.equal(playbackRequests(),beforeImport);console.log('PASS bulk import parses lines and reports skips');
    await click('net-import');await evaluate("document.querySelector('#net-import-text').value='导入后故障,https://example.invalid/never'");
    failCatalog=true;await evaluate("document.querySelector('#net-import-form').dispatchEvent(new Event('submit',{cancelable:true}))");
    await waitFor("!document.querySelector('#net-import-error').hidden");
    await check("document.querySelector('#net-import-dialog').open&&document.querySelector('#net-import-text').value.includes('导入后故障')",'failed import retains input');
    failCatalog=false;await evaluate("document.querySelector('#net-import-form').dispatchEvent(new Event('submit',{cancelable:true}))");
    await waitFor("!document.querySelector('#net-import-dialog').open&&document.querySelector('#net-list').textContent.includes('导入后故障')");assert.equal(catalog.length,29);console.log('PASS import retries after storage failure');
    // ---- second bulk import in the same session ----
    await click('net-import');
    await waitFor("document.querySelector('#net-import-dialog').open");
    await evaluate("document.querySelector('#net-import-text').value='第二批台,https://example.invalid/second-batch'");
    await evaluate("document.querySelector('#net-import-form').dispatchEvent(new Event('submit',{cancelable:true}))");
    await waitFor("!document.querySelector('#net-import-dialog').open && document.querySelector('#net-list').textContent.includes('第二批台')");
    assert.equal(catalog.length,30);assert.equal(requests.filter(r=>r.action==='import').length,4);
    console.log('PASS bulk import can run again after a successful import');
    // ---- bulk delete ----
    await evaluate("if(document.querySelector('#net-manage').getAttribute('aria-pressed')==='false')document.querySelector('#net-manage').click()");
    await waitFor("document.querySelector('#net-manage').getAttribute('aria-pressed')==='true' && document.querySelector('[data-key=select-1]')");
    const bulkA=catalog.find(s=>s.url==='https://example.invalid/bulk-a');
    const bulkB=catalog.find(s=>s.url==='https://example.invalid/bulk-b');
    await evaluate(`document.querySelector('[data-key=select-${bulkA.index}]').click()`);
    await evaluate(`document.querySelector('[data-key=select-${bulkB.index}]').click()`);
    await waitFor("document.querySelector('#net-bulk-delete').textContent==='删除所选 (2)'");
    await check("document.querySelector('#net-bulk-tools').hidden===false",'bulk tools appear in manage mode');
    await click('net-bulk-delete');
    await waitFor("document.querySelector('#net-bulk-delete-dialog').open && document.querySelector('#net-bulk-delete-count').textContent==='2'");
    await check("document.querySelector('#net-bulk-delete-names').textContent.includes('批量台 A')",'bulk delete dialog lists the selection');
    const beforeBulk=playbackRequests();
    await click('net-bulk-delete-confirm');
    await waitFor("!document.querySelector('#net-bulk-delete-dialog').open && document.querySelector('#net-bulk-delete').textContent==='删除所选 (0)' && !document.querySelector('#net-list').textContent.includes('批量台 A')");
    assert.equal(catalog.length,28);
    const bulkReq=requests.filter(r=>r.action==='remove').at(-1);
    assert.ok(bulkReq.items.split('\n').length===2&&!bulkReq.items.includes('批量台'));
    assert.equal(playbackRequests(),beforeBulk);console.log('PASS bulk delete removes selected stations');
    await evaluate("document.querySelector('#net-select-all').click()");
    await waitFor("document.querySelector('#net-bulk-delete').textContent!=='删除所选 (0)'");
    await evaluate("document.querySelector('#net-select-all').click()");
    await waitFor("document.querySelector('#net-bulk-delete').textContent==='删除所选 (0)'");
    console.log('PASS select all toggles visible rows');
    radio.catalogEditable=false;await refresh();await check("document.querySelector('#net-add').disabled && document.querySelector('#net-import').disabled && document.querySelector('#net-manage').disabled && document.querySelector('#net-bulk-delete').disabled && document.querySelector('[data-key=select-1]').disabled",'old firmware cannot edit catalogue');
    radio.version=1;await refresh();await check("!document.querySelector('#net-capability').hidden && document.querySelector('#net-main').disabled && document.querySelector('#tune-up').disabled",'mismatched firmware disables incompatible controls');
    assert.deepEqual(errors,[]);console.log('PASS no JavaScript runtime exceptions or mock server errors');
  } finally {if(send)await send('Browser.close').catch(()=>{});socket?.close();chrome.kill();server.close();}
})().catch(e=>{console.error(e);process.exitCode=1;server.close();});
