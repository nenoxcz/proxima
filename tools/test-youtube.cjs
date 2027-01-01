// node test-youtube.cjs             Local TCP + temporary library only
// node test-youtube.cjs --online    Also cue one spoken clip in headless Chrome
// node test-youtube.cjs --speech    Play 2s of that speech-only clip in muted, headless Chrome
// node test-youtube.cjs --search    Test search UI in Chrome with a synthetic API response
// node test-youtube.cjs --ui        Exercise local controls with a simulated, silent player
'use strict';
const assert=require('node:assert/strict');
const fs=require('node:fs');
const net=require('node:net');
const os=require('node:os');
const path=require('node:path');
const {once}=require('node:events');
const {compileFunction}=require('node:vm');
const {setTimeout:wait}=require('node:timers/promises');
const speechTest=process.argv.includes('--speech');
const online=speechTest || process.argv.includes('--online');
const id='abc_123-XyZ';

// Run the unchanged CommonJS module with its files rooted in a clean temporary
// directory. Intercept Chrome launches so offline tests require only Node.js.
function loadBridge(root,launch,storage=fs) {
    const source=path.join(__dirname,'youtube.cjs');
    const mod={exports:{}};
    const localRequire=name=>name==='playwright-core' ? {chromium:{launch}} :
        name==='node:fs' ? storage : require(name);
    const load=compileFunction(fs.readFileSync(source,'utf8'),
        ['exports','require','module','__filename','__dirname'],{filename:source});
    load(mod.exports,localRequire,mod,path.join(root,'youtube.cjs'),root);
    return mod.exports;
}
async function session(bridge,body) {
    let socket;
    try {
        const port=await bridge.listen();
        socket=net.connect(port,'127.0.0.1');
        await once(socket,'connect');
        socket.setTimeout(30000,()=>socket.destroy(new Error('YouTube protocol timeout')));
        const chunks=socket[Symbol.asyncIterator]();
        let pending=Buffer.alloc(0);
        async function read(size) {
            while (pending.length<size) {
                const chunk=await chunks.next();
                assert(!chunk.done,'Incomplete protocol response');
                pending=Buffer.concat([pending,chunk.value]);
            }
            const data=pending.subarray(0,size);
            pending=pending.subarray(size);
            return data;
        }
        async function call(input,expected) {
            const payload=Buffer.from(input);
            const header=Buffer.alloc(8);
            header.writeUInt32LE(0x31545950);
            header.writeUInt32LE(payload.length,4);
            socket.write(header.subarray(0,3));
            socket.write(Buffer.concat([header.subarray(3),payload]));
            const response=await read(8);
            assert.equal(response.readUInt32LE(0),0x31525950);
            assert.equal(response.readUInt32LE(4),expected,'Unexpected status for '+String(input).slice(0,80));
            if (expected!==5) return;
            const count=(await read(4)).readUInt32LE();
            assert(count<=100);
            const rows=[];
            for (let i=0;i<count;i++) {
                const row=await read(256);
                assert.equal(row[11],0);
                const end=row.indexOf(0,12);
                assert(end>=12 && end<=251,'Unterminated title');
                const title=new TextDecoder('utf-8',{fatal:true}).decode(row.subarray(12,end));
                rows.push({id:row.toString('ascii',0,11),title,flags:row.readUInt32LE(252)});
            }
            return rows;
        }
        await body(call,()=>call('@list',5));
    } finally {
        socket?.destroy();
        await bridge.close();
    }
}
async function offline(root,file) {
    let launched=0;
    const create=loadBridge(root,async()=>{ launched++; throw Error('Unexpected Chrome launch'); });
    await session(create(false),async (call,list)=>{
        assert.deepEqual(await list(),[]);
        for (const input of ['file:///blocked','http://127.0.0.1/','https://example.org/watch?v='+id,
            'https://youtube.com.example.org/watch?v='+id,'https://user@youtube.com/watch?v='+id,
            'https://youtu.be/short','@add search words','@star '+id,'@remove '+id,Buffer.from([0xff])])
            await call(input,2);
        for (const link of [id,'youtu.be/'+id+'?t=3','www.youtube.com/watch?v='+id+'&t=6',
            'https://music.youtube.com/watch?v='+id,'https://m.youtube.com/shorts/'+id,
            'https://youtube.com/live/'+id,'https://www.youtube.com/embed/'+id])
            await call('@add '+link,4);
        assert.deepEqual(await list(),[{id,title:id,flags:0}]);
        await call('@star '+id,4);
        for (let i=1;i<100;i++) await call('@add '+String(i).padStart(11,'0'),4);
        await call('@add 99999999999',2);
        assert.equal((await list()).length,100);
    });
    const saved=fs.readFileSync(file,'utf8');
    await session(create(true),async(call,list)=>{
        assert.deepEqual(await list(),[]);
        await call('@add '+id,4);
    });
    assert.equal(fs.readFileSync(file,'utf8'),saved,'Snapshot modified saved queue');
    await session(create(false),async(call,list)=>{
        const rows=await list();
        assert.equal(rows.length,100);
        assert.deepEqual(rows[0],{id,title:id,flags:1});
        await call('@remove '+id,4);
        assert.equal((await list()).length,99);
    });
    assert.equal(JSON.parse(fs.readFileSync(file,'utf8')).queue.length,99);
    const long='한글 제목 '.repeat(60);
    fs.writeFileSync(file,JSON.stringify([{id,title:long,star:true,updated:Date.now()},{id},{id:'../file'}]));
    await session(create(false),async(call,list)=>{
        const rows=await list();
        assert.equal(rows.length,1);
        assert(rows[0].title.length>0 && long.startsWith(rows[0].title));
        assert.equal(rows[0].flags,1);
        await call('x'.repeat(1025),2);
    });
    assert.equal(launched,0);
    console.log('PASS local TCP, URL validation, UTF-8, queue limits, favorites, persistence and snapshot isolation');
}
function localPlayer() {
    // No Chrome process or public URL. The stub records only the loopback
    // host page, so tests can exercise the same POST route used by its UI.
    let home='about:blank';
    const tab={
        on(){},isClosed:()=>false,url:()=>home,bringToFront:async()=>{},
        goto:async url=>{assert.match(url,/^http:\/\/127\.0\.0\.1:\d+\/[a-f0-9]+$/);home=url;}
    };
    const launch=async()=>({newContext:async()=>({newPage:async()=>tab}),close:async()=>{}});
    async function post(action,track,label,status=4) {
        assert.equal(new URL(home).hostname,'127.0.0.1');
        const response=await fetch(home,{
            method:'POST',redirect:'error',signal:AbortSignal.timeout(3000),
            headers:{'Content-Type':'application/json',Origin:new URL(home).origin},
            body:JSON.stringify({action,id:track,label})
        });
        assert.equal(response.status,200);
        const state=await response.json();
        assert.equal(state.status,status);
        assert(Array.isArray(state.playlists));
        return state;
    }
    return {launch,post};
}
async function checkQueueChanges(root,file) {
    const {launch,post}=localPlayer();
    const other='00000000002', last='00000000003', absent='00000000004';
    const create=loadBridge(root,launch);
    fs.writeFileSync(file,'[]');
    await session(create(false),async(call,list)=>{
        await call('@add '+other,4);
        await call(id,0);
        await call('@star '+id,4);
        await call('@add '+last,4);
        const top=await post('up',id);
        assert.deepEqual(top.queue.map(t=>t.id),[id,other,last]);
        assert.equal(top.current,id);
        assert.equal((await post('up',id)).revision,top.revision);
        assert.equal((await post('down',last)).revision,top.revision);
        await call('@down '+last,4);
        await call('@up '+id,4);
        await call('@up '+absent,2);
        await call('@down https://youtu.be/'+last,2);
        await post('down',absent,null,2);
        await call('@down '+id,4);
        await call('@up '+last,4);
        assert.deepEqual((await list()).map(t=>t.id),[other,last,id]);
        const moved=await post('down',other);
        assert.deepEqual(moved.queue.map(t=>t.id),[last,other,id]);
        assert.equal(moved.current,id);
        assert.equal(moved.queue[2].star,true);
        await post('rename',id,123,2);
        await post('rename',id,'  ',2);
        await post('rename',absent,'missing',2);
        await post('rename',id,'   내 이름   ');
        const state=await post('title',id,'새 영상 제목');
        assert.equal(state.queue[2].alias,'내 이름');
        assert.equal(state.queue[2].title,'새 영상 제목');
        assert.deepEqual((await list())[2],{id,title:'내 이름',flags:3});
        await post('rename',id,'');
        assert.equal((await list())[2].title,'새 영상 제목');
        await post('rename',id,'보관할 이름');
    });
    const old=JSON.parse(fs.readFileSync(file,'utf8'));
    old.queue[2].updated=0; // Simulate expiry of the remote title only.
    fs.writeFileSync(file,JSON.stringify(old));
    await session(create(false),async(call,list)=>{
        const rows=await list();
        assert.deepEqual(rows.map(t=>t.id),[last,other,id]);
        assert.deepEqual(rows[2],{id,title:'보관할 이름',flags:1});
    });
    const before=fs.readFileSync(file,'utf8');
    const failure=loadBridge(root,launch,{...fs,renameSync(){throw Error('simulated storage failure');}});
    await session(failure(false),async(call,list)=>{
        const rows=await list();
        await call('@up '+id,3);
        assert.deepEqual(await list(),rows);
    });
    assert.equal(fs.readFileSync(file,'utf8'),before);
    assert(!fs.readdirSync(root).some(name=>name.endsWith('.tmp')));
    const broken='[{"id":"truncated';
    fs.writeFileSync(file,broken);
    const log=console.error;
    let warning=false, bridge;
    try {
        console.error=message=>{if(message==='Cannot load YouTube-Library.json') warning=true; else log(message);};
        bridge=create(false);
    } finally { console.error=log; }
    await session(bridge,async(call,list)=>{
        assert(warning);
        assert.deepEqual(await list(),[]);
        assert.equal(fs.readFileSync(file,'utf8'),broken);
        await call('@add '+id,4);
    });
    const backups=fs.readdirSync(root).filter(name=>name.endsWith('.bak'));
    assert.equal(backups.length,1);
    assert.equal(fs.readFileSync(path.join(root,backups[0]),'utf8'),broken);
    assert.equal(JSON.parse(fs.readFileSync(file,'utf8')).queue[0].id,id);
    console.log('PASS queue ordering, selection, favorites, aliases, durable changes and recovery');
}
async function checkPlaylists(root,file) {
    const {launch,post}=localPlayer();
    const create=loadBridge(root,launch);
    const name='산책 🎧', second='🌕'.repeat(40), other='00000000002', last='00000000003';
    const legacy=JSON.stringify([{id,alias:'첫 곡',star:true},{id:other},{id:last}]);
    fs.writeFileSync(file,legacy);
    await session(create(false),async(call,list)=>{
        await call(id,0);
        const initial=await post('read');
        assert.deepEqual(initial.playlists,[]);
        assert.equal(initial.queue[0].alias,'첫 곡');
        assert.equal(fs.readFileSync(file,'utf8'),legacy,'Read changed the old library');
        for (const bad of ['','  ',null,42,{},'a\nb','\ud800',second+'a'])
            await post('createList',null,bad,2);
        await post('deleteList',null,'missing',2);
        await post('inList',id,name,2);
        assert.equal((await post('read')).revision,initial.revision);
        const state=await post('createList',null,'  '+name.normalize('NFD')+'  ');
        assert.equal(state.revision,initial.revision+1);
        assert.deepEqual(state.playlists,[{name,ids:[]}]);
        await post('createList',null,name,2);
        await post('inList','missing-id!',name,2);
        await post('createList',null,second);
        await post('inList',last,name);
        await post('inList',id,name);
        await post('inList',other,name);
        await post('inList',id,second);
        assert.deepEqual((await post('read')).playlists,[
            {name,ids:[id,other,last]},{name:second,ids:[id]}
        ]);
        await post('inList',other,name);
        await call('@up '+last,4);
        await call('@up '+last,4);
        const moved=await post('read');
        assert.deepEqual(moved.playlists,[{name,ids:[last,id]},{name:second,ids:[id]}]);
        assert.equal(moved.current,id);
        assert.equal((await list())[1].flags,3);
        assert.deepEqual((await post('search',null,'',2)).playlists,moved.playlists);
    });
    const stored=JSON.parse(fs.readFileSync(file,'utf8'));
    assert.equal(stored.version,2);
    assert.equal(stored.playlists.length,2);
    assert(fs.readdirSync(root).some(f=>f.endsWith('.bak') && fs.readFileSync(path.join(root,f),'utf8')===legacy));
    const before=fs.readFileSync(file,'utf8');
    const failure=loadBridge(root,launch,{...fs,renameSync(){throw Error('simulated storage failure');}});
    await session(failure(false),async call=>{
        await call('',0);
        const initial=await post('read');
        const failed=await post('inList',id,name,3);
        assert.deepEqual(failed.playlists,initial.playlists);
        assert.equal(failed.revision,initial.revision);
    });
    assert.equal(fs.readFileSync(file,'utf8'),before);
    await session(create(true),async call=>{
        await call('',0);
        assert.deepEqual((await post('read')).playlists,[]);
        await post('createList',null,'temporary');
    });
    assert.equal(fs.readFileSync(file,'utf8'),before);
    await session(create(false),async(call,list)=>{
        await call(id,0);
        const initial=await post('read');
        assert.deepEqual(initial.playlists,stored.playlists);
        const removed=await post('deleteList',null,second);
        assert.deepEqual(removed.queue,initial.queue);
        assert.equal(removed.current,id);
        assert.deepEqual(removed.playlists,[{name,ids:[last,id]}]);
        await post('createList',null,'또 다른 목록');
        await post('inList',id,'또 다른 목록');
        await call('@remove '+id,4);
        assert.deepEqual((await post('read')).playlists,[
            {name,ids:[last]},{name:'또 다른 목록',ids:[]}
        ]);
        assert.equal((await list()).length,2);
    });
    const saved=JSON.parse(fs.readFileSync(file,'utf8'));
    assert.deepEqual(saved.playlists,[{name,ids:[last]},{name:'또 다른 목록',ids:[]}]);
    console.log('PASS playlist names, membership, ordering, removal, old format migration, isolated snapshots and rollback');
}
async function checkOnline(root) {
    const {chromium}=require('playwright-core');
    let browser;
    const create=loadBridge(root,async opts=>{
        assert.equal(opts.channel,'chrome');
        assert.equal(opts.headless,true);
        browser=await chromium.launch(opts);
        return browser;
    });
    // "Me at the zoo" is a speech-only clip. Default online test stops at CUED.
    const speech='jNQXAC9IVRw';
    await session(create(true),async(call,list)=>{
        await call(speech,0);
        const page=browser.contexts()[0].pages()[0];
        const frame=page.locator('iframe[src*="youtube.com/embed/'+speech+'"]').first();
        await frame.waitFor({state:'visible',timeout:15000});
        const src=new URL(await frame.getAttribute('src'));
        assert.equal(src.searchParams.get('origin'),new URL(page.url()).origin);
        assert.equal(src.searchParams.get('autoplay'),'0');
        assert.equal(src.searchParams.get('controls'),'1');
        const {width,height}=await frame.boundingBox();
        assert(width>=480 && height>=270 && Math.abs(width/height-16/9)<.02);
        await page.waitForFunction(()=>{
            const iframe=document.querySelector('iframe[src*="youtube.com/embed/"]');
            return iframe && window.YT?.get?.(iframe.id)?.getPlayerState?.()===5;
        },null,{timeout:15000});
        let row;
        for (let i=0;i<30;i++) {
            [row]=await list();
            if (row?.title && row.title!==speech) break;
            await wait(100);
        }
        assert.equal(row?.id,speech);
        assert.equal(row.flags,2);
        assert.match(row.title,/me at the zoo/i);
        console.log('PASS Chrome '+browser.version()+', official YouTube player cued, title received, autoplay disabled');
        if (speechTest) {
            await frame.click({position:{x:width/2,y:height/2}});
            await page.waitForFunction(()=>player.getPlayerState()===1 && player.getCurrentTime()>2,null,{timeout:20000});
            const elapsed=await page.evaluate(()=>{player.pauseVideo();return player.getCurrentTime();});
            await page.waitForFunction(()=>player.getPlayerState()===2,null,{timeout:5000});
            console.log('PASS speech playback and pause after '+elapsed.toFixed(2)+'s');
            await page.selectOption('#fade','3');
            const base=await page.evaluate(()=>{
                const volume=player.getVolume();
                player.seekTo(player.getDuration()-4.5,true);player.playVideo();return volume;
            });
            assert(base>0);
            await page.waitForFunction(v=>player.getPlayerState()===1&&player.getVolume()<v*.45,base,{timeout:12000});
            const reduced=await page.evaluate(()=>{const v=player.getVolume();player.pauseVideo();return v;});
            await page.waitForFunction(v=>player.getPlayerState()===2&&player.getVolume()===v,base,{timeout:5000});
            console.log('PASS YouTube player-only fade '+base+' -> '+reduced+' -> '+base+' on pause');
        }
        await wait(1100);
        const q='동물원 소개';
        await call(q,1);
        const tabs=browser.contexts()[0].pages();
        assert(tabs.includes(page) && !page.isClosed());
        assert(tabs.some(t=>{
            const u=new URL(t.url());
            return u.hostname==='www.youtube.com' && u.pathname==='/results' && u.searchParams.get('search_query')===q;
        }));
        console.log('PASS official Korean search with player tab preserved');
    });
    assert(!browser.isConnected(),'Test Chrome did not close');
}
async function checkSearch(root){
    const {chromium}=require('playwright-core');
    let browser, received;
    const create=loadBridge(root,async options=>browser=await chromium.launch(options));
    const original=globalThis.fetch;
    process.env.YOUTUBE_API_KEY='local-test-only';
    globalThis.fetch=async(url,options)=>{
        received={url,options};
        return Response.json({items:[{id:{videoId:id},snippet:{title:'연결 &amp; 확인',channelTitle:'채널'}}]});
    };
    try {
        await session(create(true),async(call,list)=>{
            await call('검색 시험',1);
            const page=browser.contexts()[0].pages()[0];
            const add=page.locator('#results [data-add]');
            await add.waitFor({state:'visible',timeout:5000});
            assert.equal(received.url.origin,'https://youtube.googleapis.com');
            assert.equal(received.url.searchParams.get('q'),'검색 시험');
            assert.equal(received.options.headers['X-Goog-Api-Key'],'local-test-only');
            assert(!received.url.href.includes('local-test-only'));
            assert(!(await page.content()).includes('local-test-only'));
            await add.click();
            await page.waitForFunction(()=>document.querySelector('#results [data-add]').disabled);
            assert.deepEqual(await list(),[{id,title:'연결 & 확인',flags:0}]);
            await page.locator('#all').click();
            await page.locator('#rows .track').waitFor({state:'visible'});
            assert.equal(await page.locator('iframe').count(),0);
            await page.locator('#continuous').click();
            assert.equal(await page.locator('#continuous').getAttribute('aria-pressed'),'true');
            console.log('PASS guest query, mock API, Korean results, add without playback, opt-in continuous mode');
        });
    } finally {globalThis.fetch=original;delete process.env.YOUTUBE_API_KEY;}
}
async function checkUi(root) {
    const {chromium}=require('playwright-core');
    let browser;
    const errors=[];
    const create=loadBridge(root,async options=>browser=await chromium.launch(options));
    await session(create(true),async(call,list)=>{
        await call('',0);
        const page=browser.contexts()[0].pages()[0];
        page.setDefaultTimeout(4000);
        page.on('pageerror',e=>errors.push(e.message));
        await page.setViewportSize({width:1060,height:785});
        const local=new URL(page.url()).origin;
        await page.context().route('**/*',route=>{
            if(new URL(route.request().url()).origin===local)return route.continue();
            return route.abort();
        });
        await page.locator('#screen .cover').waitFor();
        const capture=async name=>{
            if(process.argv.includes('--screenshots'))
                await page.screenshot({path:name+'.png',fullPage:true,animations:'disabled',caret:'hide'});
        };
        await capture('blank');
        // Supply only titles and state transitions. No remote player, media or audio.
        await page.evaluate(()=>{
            window.YT={Player:class {
                constructor(box,options){
                    this.options=options;this.state=5;this.box=box;
                    this.box.title=byId(options.videoId).title;
                    this.box.textContent='UI test';queueMicrotask(()=>options.events.onReady({target:this}));
                }
                getIframe(){return this.box;}
                getPlayerState(){return this.state;}
                send(data){this.state=data;this.options.events.onStateChange({data,target:this});}
                pauseVideo(){this.send(2);}
                playVideo(){this.send(1);}
                seekTo(){}
                destroy(){this.box.remove();}
            }};
        });
        const click=selector=>page.locator(selector).first().click();
        const waitSelected=track=>page.waitForFunction(value=>selected===value&&player?.state===5,track);
        const entries=['새벽의 첫 기차','노을 아래 산책','Quiet Waters','오후의 창가','서울의 밤','The Long Way Home'];
        const ids=entries.map((_,i)=>String(i+1).padStart(11,'0'));
        for(const [i,name] of entries.entries()){
            assert(await page.evaluate(([track,label])=>sync('add',track,label),[ids[i],name]));
        }
        await click('#rows .favorite');
        await page.locator('#rows .favorite[aria-pressed=true]').waitFor();
        await click('#newList');
        await page.locator('#listTools input').fill('산책할 때');
        await page.locator('#listTools input').press('Enter');
        await page.waitForFunction(()=>collection==='산책할 때');
        await page.locator('#query').fill('https://youtu.be/'+ids[1]);
        await click('#add');
        await page.locator('#rows .track').waitFor();
        assert.equal(await page.locator('#rows .track').count(),1);
        await click('#all');
        await click('#rows .more');
        await click('[data-action=lists]');
        await click('[data-action=inList]');
        await page.waitForFunction(()=>playlists[0].ids.length===2);
        await click('[data-action=done]');
        await click('#rows .more');await click('[data-action=rename]');
        await page.locator('#rows .rename input').fill('아침의 첫 기차');
        await page.locator('#rows .rename input').press('Enter');
        await page.waitForFunction(()=>rows[0].alias==='아침의 첫 기차');
        await click('#rows .more');await click('[data-action=down]');
        await page.waitForFunction(track=>rows[1].id===track,ids[0]);
        await click('[data-action=up]');
        await page.waitForFunction(track=>rows[0].id===track,ids[0]);
        await click('#rows .more');
        await click('#stars');assert.equal(await page.locator('#rows .track').count(),1);
        await click('#all');await click('#filterToggle');
        await page.locator('#filter').fill('quiet');
        assert.equal(await page.locator('#rows .track').count(),1);
        await click('#filterClose');
        await page.locator('#toast').waitFor({state:'hidden'});
        await capture('queue');
        await page.locator('#collections').selectOption('산책할 때');
        await click('#next');await waitSelected(ids[0]);
        await click('#next');await waitSelected(ids[1]);
        assert(await page.locator('#next').isDisabled());
        await click('#prev');await waitSelected(ids[0]);
        await click('#shuffle');
        assert.equal(await page.locator('#shuffle').getAttribute('aria-pressed'),'true');
        await click('#shuffle');await click('#repeat');
        await page.evaluate(()=>player.send(0));
        await page.waitForFunction(track=>selected===track&&player?.state===1,ids[1]);
        await page.evaluate(()=>player.send(0));
        await page.waitForFunction(track=>selected===track&&player?.state===1,ids[0]);
        await click('#repeat');await page.evaluate(()=>player.send(0));
        assert.equal(await page.evaluate(()=>player.state),1);
        await page.locator('#timer').selectOption('15');
        assert.match(await page.locator('#remaining').textContent(),/남음/);
        await page.evaluate(()=>{sleepAt=Date.now()-1;timerTick();});
        assert.deepEqual(await page.evaluate(()=>[continuous,repeat,player.state,sleepAt]),[false,0,2,0]);
        await click('#dropList');await click('#listTools .danger');
        await page.waitForFunction(()=>playlists.length===0);
        assert.equal((await list()).length,entries.length);
        await click('#rows .more');await click('[data-action=remove]');
        assert.equal((await list()).length,entries.length);
        await click('#rows .actions .danger');
        await page.waitForFunction(()=>!selected);
        assert.equal((await list()).length,entries.length-1);
        assert.deepEqual(errors,[]);
        console.log('PASS local Chrome UI, playlist edits, queue filter, shuffle, repeat, sleep timer and confirmation');
    });
}
async function main() {
    delete process.env.YOUTUBE_API_KEY;
    const root=fs.mkdtempSync(path.join(os.tmpdir(),'proxima-yt-'));
    try {
        fs.copyFileSync(path.join(__dirname,'youtube.html'),path.join(root,'youtube.html'));
        const file=path.join(root,'YouTube-Library.json');
        await offline(root,file);
        await checkQueueChanges(root,file);
        await checkPlaylists(root,file);
        if (process.argv.includes('--ui')) await checkUi(root);
        if (process.argv.includes('--search')) await checkSearch(root);
        if (online) await checkOnline(root);
    } finally {
        for (const name of fs.readdirSync(root)) {
            if (name!=='youtube.html' && !/^YouTube-Library\.json(?:\.\w+\.(?:bak|tmp))?$/.test(name)) continue;
            const file=path.join(root,name);
            if (fs.existsSync(file)) fs.unlinkSync(file);
        }
        fs.rmdirSync(root);
    }
}
main().catch(err=>{console.error(err);process.exitCode=1;});
