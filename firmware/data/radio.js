/* Shared device state comes from app.js's status poll; no audio runs in the browser. */
window.NetRadio = (() => {
    'use strict';
    let host, r = null, connected = false, view = 'analog', lastMode = null, legacyActive = false;
    let catalog = [], categories = [], recent = [], loadedRevision = null, loading = false, loadEpoch = 0;
    let category = -2, search = '', renderKey = '', transportEpoch = 0, pending = 0, playRequested = false, selectAddedUrl = '';
    let switching = false, switchStarted = 0, expectedExit = 0, switchFailed = false;
    let lastUptime = null, lastError = '', volumeTarget = null, volumeTimer, volumeBusy = false, dragging = false;
    let playerVisible = true, savedScroll = {}, initialized = false, restoreScroll = false;
    let managing = false, editing = false, deleteTarget = null;
    const $ = id => document.getElementById(id);
    const capability = () => r?.version === 2;
    const network = () => r?.mode === 'network';
    const canSend = () => connected && capability() && !host.busy() && !r.exiting && !switching;
    const canEdit = () => canSend() && r.catalogEditable === true && !editing && !pending;
    const value = () => volumeTarget ?? r?.volume ?? 0;
    const errors = {wifi_disconnected:'设备 Wi-Fi 未连接',scan_busy:'设备正在扫描',play_rejected:'播放请求未完成',stop_failed:'停止失败，请重试切换',stop_timeout:'停止超时，请重试切换',not_network_mode:'设备已退出网络模式'};

    function remember() {
        try { sessionStorage.setItem('ats-radio-browse', JSON.stringify({category,search,savedScroll})); } catch {}
    }
    function selectView(next) {
        if(next === 'network' && view !== next) restoreScroll = true;
        view = next; document.body.dataset.source = next;
        $('analog-deck').hidden = next !== 'analog'; $('network-deck').hidden = next !== 'network';
        $('source-analog').setAttribute('aria-pressed',String(next === 'analog'));
        $('source-network').setAttribute('aria-pressed',String(next === 'network'));
        host.refreshControls(); render();
        if(next === 'network' && catalog.length) { $('network-deck').scrollTop = savedScroll[category] || 0; restoreScroll = false; }
        if(next === 'network' && capability() && connected) loadCatalog();
    }
    function stateLabel() {
        if(!connected) return '状态已过期';
        if(r?.exiting) return '正在退出';
        if(r?.pending) return '正在处理';
        if(r?.stopping) return '正在停止';
        if(r?.playState === 1) return r.retry ? `重连中 ${r.retry}/3` : '连接中';
        if(r?.playState === 2) return r.muted ? '播放中 · 已静音' : '播放中';
        return r?.playState === 3 ? '连接失败' : '已停止';
    }
    function mainLabel() {
        if(r?.exiting || r?.stopping) return '正在停止…';
        if(playRequested) return '取消连接';
        if(r?.playState === 1) return '取消连接';
        if(r?.playState === 2) return '停止播放';
        if(r?.playState === 3) return '重试连接';
        return r?.url || r?.lastSuccessfulStation >= 0 ? '继续播放' : '选择电台';
    }
    function button(label, fn, options = {}) {
        const b = document.createElement('button'); b.type = 'button'; b.className = 'btn ' + (options.className || '');
        b.textContent = label; b.disabled = !!options.disabled;
        if(options.key) b.dataset.key = options.key;
        if(options.label) b.setAttribute('aria-label',options.label);
        if(options.pressed !== undefined) b.setAttribute('aria-pressed',String(options.pressed));
        b.addEventListener('click', fn); return b;
    }
    function renderList(force = false) {
        const key = JSON.stringify([loadedRevision,category,search,r?.currentStation,r?.playState,r?.muted,r?.mode,r?.stopping,r?.pending,r?.retry,canSend(),pending,managing,canEdit()]);
        if(!force && key === renderKey) return; renderKey = key;
        const focused = document.activeElement?.dataset.key;
        $('net-categories').replaceChildren(...categories.map(c => button(`${c.name} (${c.count})`, () => {
            savedScroll[category] = $('network-deck').scrollTop;
            category = c.index; search = ''; $('net-search').value = ''; renderList(true); remember();
            $('network-deck').scrollTop = savedScroll[category] || 0;
        }, {pressed:category === c.index,key:`category-${c.index}`})));
        let rows = category === -3 ? recent : catalog.filter(s => category === -2 || (category === -1 ? s.favorite : s.group === category));
        const needle = search.toLocaleLowerCase(); rows = rows.filter(s => s.name.toLocaleLowerCase().includes(needle));
        $('net-count').textContent = `${rows.length} 个电台`;
        const list = $('net-list'); list.replaceChildren();
        if(!rows.length) {
            const empty = document.createElement('li'); empty.className = 'net-empty';
            empty.textContent = loading ? '正在加载电台…' : search ? '没有匹配的电台' : category === -1 ? '暂无收藏，点击 ☆ 添加' : category === -3 ? '还没有成功播放记录' : '暂无电台'; list.append(empty);
        }
        for(const station of rows) {
            const current = station.index === r?.currentStation && network();
            const li = document.createElement('li'); li.className = 'net-row' + (current ? ' current' : '') + (managing ? ' manage' : '');
            const info = document.createElement('div'); info.className = 'net-row-main';
            const name = document.createElement('strong'); name.textContent = station.name;
            const sub = document.createElement('small'); sub.textContent = (categories.find(c=>c.index===station.group)?.name || '直播电台') + (station.sourceCount > 1 ? ` · ${station.sourceCount} 条线路，失败自动切换` : '') + (current ? ' · ' + stateLabel() : ''); info.append(name,sub);
            if(managing) {
                const url = document.createElement('small'); url.textContent = station.url; info.append(url);
                li.append(info, button('删除',()=>confirmDelete(station), {className:'danger',disabled:!canEdit(),label:'删除'+station.name,key:`delete-${station.index}`})); list.append(li); continue;
            }
            li.append(info,button(current && r.playState === 2 ? '正在播放' : '播放', () => play(station.index),{disabled:!canSend(),label:'播放'+station.name,key:`play-${station.index}`}),
                button(station.favorite ? '★' : '☆',()=>favorite(station.index,!station.favorite),{className:'net-star',disabled:!canSend()||pending>0,pressed:station.favorite,label:(station.favorite?'取消收藏':'收藏')+station.name,key:`fav-${station.index}`})); list.append(li);
        }
        if(focused) [...document.querySelectorAll('[data-key]')].find(x=>x.dataset.key===focused)?.focus({preventScroll:true});
    }
    function render() {
        if(!initialized) return;
        $('net-capability').hidden = !connected || capability();
        const unavailable = !canSend();
        $('net-add').disabled = !canEdit() || !categories.some(c=>c.index>=0) || r.customCount >= r.customLimit;
        $('net-manage').disabled = !connected || !capability() || r.catalogEditable !== true || editing;
        $('net-manage').textContent = managing ? '完成管理' : '管理列表';
        $('net-manage').setAttribute('aria-pressed',String(managing));
        $('net-catalog-help').textContent = r?.catalogError ? '设备电台列表读取异常，暂时无法维护，请检查设备存储。' : r?.catalogEditable !== true ? '更新固件后可在这里新增、删除电台。' : `自定义电台 ${r.customCount} / ${r.customLimit} · 修改保存在设备中` + (managing ? ' · 点击删除后需确认' : '');
        $('net-back').textContent = managing ? '完成管理，返回播放区' : '↑ 返回播放区';
        $('net-add-save').disabled = !canEdit(); $('net-add-save').textContent = editing ? '正在保存…' : '保存电台';
        $('net-delete-confirm').disabled = !canEdit();
        document.querySelectorAll('[data-catalog-close]').forEach(b=>b.disabled=editing);
        $('net-station').textContent = r?.station || (r?.url ? '临时电台' : '选择一个电台');
        $('net-title').textContent = r?.title || (r?.currentStation >= 0 ? categories.find(c=>c.index===catalog.find(s=>s.index===r.currentStation)?.group)?.name || '直播电台' : r?.url ? '临时播放 · 暂不支持收藏' : '从列表选择电台开始收听');
        $('net-state').textContent = stateLabel();
        $('net-main').textContent = $('net-mini-action').textContent = mainLabel();
        $('net-main').disabled = $('net-mini-action').disabled = unavailable || !!r?.stopping;
        $('net-favorite').textContent = r?.favorite ? '★ 已收藏' : '☆ 收藏'; $('net-favorite').setAttribute('aria-pressed',String(!!r?.favorite));
        $('net-favorite').disabled = unavailable || pending > 0 || !(r?.currentStation >= 0);
        $('net-volume-value').textContent = capability() ? value() : '—';
        if(!dragging && $('net-volume').valueAsNumber !== value()) $('net-volume').value = value();
        for(const id of ['net-volume','net-volume-down','net-volume-up','net-mute']) $(id).disabled = unavailable || !network();
        $('net-mute').textContent = r?.muted ? '取消静音' : '静音'; $('net-mute').setAttribute('aria-pressed',String(!!r?.muted));
        $('net-output').textContent = !network() ? '设备当前处于普通收音' : r?.muted ? '已静音，直播连接保留' : r?.playState === 0 ? '已停止，仍在网络模式' : '声音由设备喇叭播放';
        for(const id of ['net-more','net-custom-open','net-exit-confirm']) $(id).disabled = unavailable;
        $('source-analog').disabled = !connected || (switching && !switchFailed) || (network() && !capability());
        $('source-network').disabled = switching && !switchFailed;
        $('source-analog').textContent = switching && !switchFailed ? '切换中…' : '普通收音';
        $('source-status').textContent = !connected ? '设备未连接' : switching ? (switchFailed ? '切换未完成，请重试' : '正在停止网络播放，恢复普通收音…') : network() ? '网络电台模式' : '普通收音模式';
        $('source-retry').hidden = !switchFailed; $('source-retry').disabled = !connected;
        $('net-mini-title').textContent = (r?.station || '网络电台') + ' · ' + stateLabel();
        $('net-mini').hidden = playerVisible || view !== 'network';
        renderList();
    }
    async function loadCatalog(force = false) {
        if(!connected || !capability() || loading || (!force && loadedRevision === r.catalogRevision)) return;
        const revision = r.catalogRevision, epoch = loadEpoch; loading = true; renderList(true);
        try {
            const [cs,all,rec] = await Promise.all([
                host.fetch('/api/radio?action=categories',6000),host.fetch('/api/radio?action=list&category=-2',6000),host.fetch('/api/radio?action=list&category=-3',6000)
            ]);
            if(epoch !== loadEpoch) return;
            if(!Array.isArray(cs)||!Array.isArray(all)||!Array.isArray(rec)) throw new Error('电台数据格式不匹配');
            categories = cs; catalog = all; recent = rec; loadedRevision = revision;
            if(selectAddedUrl) {
                const added=catalog.find(s=>s.url===selectAddedUrl);
                if(added) {category=added.group;selectAddedUrl='';remember();}
            }
            if(!categories.some(c=>c.index===category)) category=-2;
            $('net-list-error').hidden = $('net-reload').hidden = true;
        } catch(error) {
            if(epoch !== loadEpoch) return;
            $('net-list-error').textContent = '列表加载失败：'+error.message; $('net-list-error').hidden = $('net-reload').hidden = false;
        } finally { loading = false; renderList(true); render(); if(restoreScroll && catalog.length) { $('network-deck').scrollTop = savedScroll[category] || 0; restoreScroll = false; } }
    }
    async function command(action, fields = {}, label = '操作网络电台', isTransport = false) {
        if(!connected || !capability()) return false;
        if(action === 'play' || action === 'resume') host.cancelAnalogPending();
        if(isTransport) playRequested = action === 'play' || action === 'resume';
        const epoch = isTransport ? ++transportEpoch : transportEpoch;
        pending++; render();
        try {
            const ok = await host.post('/api/radio', {action,...fields}, label, () => (!isTransport && action !== 'volume' && action !== 'mute') || epoch === transportEpoch);
            if(isTransport && epoch === transportEpoch && (!ok || !r?.pending)) playRequested = false;
            return ok;
        } finally { pending--; host.poll(); render(); }
    }
    function play(index) {
        if(!canSend()) return;
        if(r?.currentStation === index && r.playState === 2 && !r.stopping) { backToPlayer(); return; }
        const station = catalog.find(s=>s.index===index); if(!station) return;
        command('play',{index,url:station.url},'播放电台',true);
    }
    function mainAction() {
        if(!canSend()) return;
        if(playRequested || r.playState === 1 || r.playState === 2) command('stop',{},'停止网络播放',true);
        else if(r.url || r.lastSuccessfulStation >= 0) command('resume',{},r.playState === 3 ? '重试连接' : '继续播放',true);
        else $('net-search').focus();
    }
    async function favorite(index, desired) {
        if(!canSend() || pending) return;
        const station = catalog.find(s=>s.index===index); if(!station) return;
        if(await command('favorite',{index,url:station.url,value:desired?1:0},desired?'收藏电台':'取消收藏')) loadCatalog(true);
    }
    function validUrl(raw) {
        try { const u = new URL(raw); return ['http:','https:'].includes(u.protocol) && !u.username && !u.password && new TextEncoder().encode(raw).length < 256 && !/[\s\x00-\x1f\x7f\\]/.test(raw); } catch { return false; }
    }
    function openAdd() {
        if(!canEdit()) return;
        $('net-add-form').reset(); $('net-add-error').hidden=true;
        $('net-add-group').replaceChildren(...categories.filter(c=>c.index>=0).map(c=>new Option(c.name,c.index)));
        if(r?.categoryEditable === true) $('net-add-group').add(new Option('＋新建分类','new'));
        if(category>=0) $('net-add-group').value=category;
        updateAddGroup();
        $('net-add-dialog').showModal();
    }
    function updateAddGroup() {
        const creating=$('net-add-group').value==='new';
        $('net-add-group-fields').hidden=!creating;
        $('net-add-group-name').disabled=!creating;
        $('net-add-group-name').required=creating;
    }
    async function addStation(event) {
        event.preventDefault(); if(!canEdit()) return;
        const name=$('net-add-name').value.trim(), url=$('net-add-url').value.trim(), group=$('net-add-group').value;
        const creating=group==='new', selected=categories.find(c=>c.index===Number(group));
        const groupName=creating ? $('net-add-group-name').value.trim() : selected?.custom ? selected.name : '';
        const invalidGroup=creating && (!groupName || new TextEncoder().encode(groupName).length>=48 || /[\x00-\x1f\x7f]/.test(groupName) || categories.some(c=>c.index<0&&c.name===groupName));
        const fullGroup=creating && !categories.some(c=>c.index>=0&&c.name===groupName) && r.customCategoryCount>=r.customCategoryLimit;
        const error=!name || new TextEncoder().encode(name).length>=96 || /[\x00-\x1f\x7f]/.test(name) ? '名称不能为空，且需少于 96 字节（约 31 个汉字）。' : invalidGroup ? '请输入 1–47 字节的分类名称，不能使用全部电台、我的收藏或最近收听。' : fullGroup ? '自定义分类已达上限，请选择已有分类。' : !creating&&!selected ? '分类已变化，请重新打开新增窗口。' : !validUrl(url) ? '请输入有效且短于 256 字节的 http(s) 播放地址。' : catalog.some(s=>s.url===url) ? '这个地址已在列表中，无需重复添加。' : '';
        $('net-add-error').textContent=error; $('net-add-error').hidden=!error; if(error)return;
        editing=true;render();
        try {
            if(await command('add',{name,url,group,...(groupName?{groupName}:{})},'新增电台')) {
                $('net-add-dialog').close(); search='';$('net-search').value='';selectAddedUrl=url;
                await loadCatalog(true);
                category=catalog.find(s=>s.url===url)?.group ?? (creating?-2:Number(group));
                remember();renderList(true);host.toast('电台已保存到设备','success');
            } else { $('net-add-error').textContent='保存未确认，输入已保留。请检查提示并刷新列表后重试。';$('net-add-error').hidden=false;loadedRevision=null; }
        } finally {editing=false;render();}
    }
    function confirmDelete(station) {
        if(!canEdit())return;deleteTarget={...station};
        $('net-delete-name').textContent=station.name;$('net-delete-url').textContent=station.url;
        $('net-delete-description').textContent='将从设备列表、收藏和最近收听中删除。'+(station.sourceCount > 1 ? `同时删除该电台的 ${station.sourceCount} 条线路。` : '')+((r.currentStation===station.index || r.url===station.url) ? '当前播放会继续，删除后作为临时电台；需要停播时请点击“停止播放”。' : '不会切换或停止当前播放。');
        $('net-delete-dialog').showModal();
    }
    async function removeStation() {
        if(!canEdit()||!deleteTarget)return;
        const target=deleteTarget;editing=true;render();
        try {
            if(await command('remove',{index:target.index,url:target.url},'删除电台')) {
                $('net-delete-dialog').close();deleteTarget=null;await loadCatalog(true);host.toast('电台已从设备列表删除','success');
            } else {loadedRevision=null;loadCatalog(true);}
        } finally {editing=false;render();}
    }
    function cancelVolume() { clearTimeout(volumeTimer); volumeTarget = null; dragging = false; }
    function changeVolume(level) {
        if(!canSend() || !network()) return;
        volumeTarget = Math.max(0,Math.min(63,Math.round(level))); $('net-volume').value=volumeTarget;render();
        clearTimeout(volumeTimer); volumeTimer = setTimeout(flushVolume,180);
    }
    async function flushVolume() {
        clearTimeout(volumeTimer);
        if(volumeBusy || volumeTarget === null || !canSend() || !network()) return;
        volumeBusy=true; const target=volumeTarget;
        try { await command('volume',{value:target},'调节网络音量'); }
        finally { volumeBusy=false; if(volumeTarget===target) volumeTarget=null; render(); if(volumeTarget!==null) flushVolume(); }
    }
    async function switchAnalog() {
        if(!connected || !capability()) return;
        if(!network()&&!r.exiting&&!r.pending&&!switching&&!pending) { selectView('analog'); return; }
        cancelVolume(); host.cancelAnalogPending();
        document.querySelectorAll('.net-dialog[open]').forEach(d=>d.close());
        switching=true;switchFailed=false;switchStarted=Date.now();expectedExit=null;
        selectView('analog');
        const ok=await command('exit',{},'切换到普通收音',true);
        if(!ok) {expectedExit=r?.requested;switchFailed=true;render();return;}
        expectedExit=r?.requested; checkSwitch();render();
    }
    function checkSwitch() {
        if(!switching) return;
        // A stale status captured before exit may arrive after the device has
        // already acknowledged it (or moved back to network playback). Once the
        // exit command is completed, release the switching lock regardless of mode.
        if(expectedExit!==null && !r.exiting&&!r.pending&&r.completed>=expectedExit){switching=false;switchFailed=false;host.refreshControls();}
        else if(r.commandError || Date.now()-switchStarted>7000) switchFailed=true;
    }
    function backToPlayer() { $('network-deck').scrollTop=0; $('net-main').focus({preventScroll:true}); }
    function apply(data) {
        if(!initialized) return;
        const next=data.radio;
        legacyActive = !!data.radioActive;
        if(next?.version!==2){r=next||null;render();return;}
        const reboot=lastUptime!==null&&next.uptime<lastUptime;
        if(reboot){loadedRevision=null;loadEpoch++;lastMode=null;lastError='';switching=false;switchFailed=false;cancelVolume();}
        lastUptime=next.uptime;r=next;
        if(!r.pending && !pending) playRequested=false;
        if(r.exiting&&!switching){switching=true;switchFailed=false;switchStarted=Date.now();expectedExit=r.requested;selectView('analog');}
        checkSwitch();
        if(lastMode!==r.mode){
            if(r.mode==='network'&&!switching)selectView('network');
            else if(lastMode==='network'&&!r.exiting)selectView('analog');
            lastMode=r.mode;
        }
        if(r.commandError&&lastError!==`${r.completed}:${r.commandError}`){host.toast(errors[r.commandError]||r.commandError,'error');lastError=`${r.completed}:${r.commandError}`;}
        render(); if(view==='network')loadCatalog();
    }
    function setOnline(value) {connected=value;if(!value){loadEpoch++;cancelVolume();}render();}
    function init(adapter) {
        host=adapter;initialized=true;
        try {const saved=JSON.parse(sessionStorage.getItem('ats-radio-browse'));if(saved){category=Number.isInteger(saved.category)?saved.category:-2;search=typeof saved.search==='string'?saved.search:'';savedScroll=saved.savedScroll||{};}}catch{}
        $('net-search').value=search;
        $('source-analog').addEventListener('click',()=>capability()?switchAnalog():selectView('analog'));
        $('source-network').addEventListener('click',()=>selectView('network'));$('source-retry').addEventListener('click',switchAnalog);
        $('net-main').addEventListener('click',mainAction);$('net-mini-action').addEventListener('click',mainAction);
        $('net-favorite').addEventListener('click',()=>favorite(r.currentStation,!r.favorite));
        $('net-mute').addEventListener('click',()=>{if(canSend()){cancelVolume();command('mute',{value:r.muted?0:1},'设置静音');}});
        $('net-volume').addEventListener('pointerdown',()=>dragging=true);$('net-volume').addEventListener('input',e=>changeVolume(Number(e.target.value)));
        $('net-volume').addEventListener('change',()=>{dragging=false;flushVolume();});$('net-volume').addEventListener('pointercancel',()=>{dragging=false;flushVolume();});
        $('net-volume-down').addEventListener('click',()=>changeVolume(value()-1));$('net-volume-up').addEventListener('click',()=>changeVolume(value()+1));
        $('net-search').addEventListener('input',e=>{search=e.target.value;renderList(true);remember();});$('net-reload').addEventListener('click',()=>loadCatalog(true));
        $('network-deck').addEventListener('scroll',()=>{savedScroll[category]=$('network-deck').scrollTop;remember();},{passive:true});
        $('net-back').addEventListener('click',()=>{managing=false;render();backToPlayer();});$('net-mini-title').addEventListener('click',backToPlayer);
        $('net-add').addEventListener('click',openAdd);$('net-add-form').addEventListener('submit',addStation);
        $('net-add-group').addEventListener('change',()=>{updateAddGroup();if($('net-add-group').value==='new')$('net-add-group-name').focus();});
        $('net-manage').addEventListener('click',()=>{managing=!managing;render();});$('net-delete-confirm').addEventListener('click',removeStation);
        document.querySelectorAll('[data-catalog-close]').forEach(b=>b.addEventListener('click',()=>{if(!editing){b.closest('dialog').close();$('net-manage').focus();}}));
        for(const id of ['net-add-dialog','net-delete-dialog']) $(id).addEventListener('cancel',e=>{if(editing)e.preventDefault();});
        $('net-more').addEventListener('click',()=>$('net-more-dialog').showModal());
        document.querySelectorAll('[data-net-close]').forEach(b=>b.addEventListener('click',()=>{b.closest('dialog').close();$('net-more').focus();}));
        $('net-custom-open').addEventListener('click',()=>{$('net-more-dialog').close();$('net-custom-dialog').showModal();});
        $('net-custom-form').addEventListener('submit',e=>{e.preventDefault();if(!canSend())return;const raw=$('net-url').value.trim();let valid=false;try{const u=new URL(raw);valid=['http:','https:'].includes(u.protocol)&&!u.username&&!u.password&&new TextEncoder().encode(raw).length<256&&!/\s/.test(raw);}catch{}if(!valid){host.toast('请输入有效且短于 256 字节的 http(s) 地址','error');return;}$('net-custom-dialog').close();command('play',{url:raw},'播放临时电台',true);});
        $('net-exit').addEventListener('click',()=>{$('net-more-dialog').close();if(r?.playState===0&&!r.stopping)switchAnalog();else $('net-exit-dialog').showModal();});
        $('net-exit-confirm').addEventListener('click',switchAnalog);
        new IntersectionObserver(entries=>{playerVisible=entries[0].isIntersecting;render();},{root:$('network-deck'),threshold:0}).observe($('net-player'));
        selectView('analog');
    }
    return {init,apply,setOnline,analogBlocked:()=>network()||legacyActive||!!r?.pending||!!r?.exiting||switching,networkView:()=>view==='network'};
})();
