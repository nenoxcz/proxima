'use strict';
// The same strictly typed parser runs in Chrome and on the guest boundary.
// The guest can request a YouTube video ID or a search, never a host URL.
const fs=require('node:fs');
const path=require('node:path');
const http=require('node:http');
const net=require('node:net');
const {randomBytes}=require('node:crypto');
const {chromium}=require('playwright-core');
const HOST='127.0.0.1';
function parseInput(raw) {
    const value=raw.trim();
    if (!value) return {id:''};
    if (/[\x00-\x1f\x7f\\]/.test(value) || new TextEncoder().encode(value).length>1024) return null;
    const isID=/^[a-zA-Z0-9_-]{11}$/;
    if (isID.test(value)) return {id:value};
    const link=/^(?:(?:www|m|music)\.)?(?:youtube\.com|youtu\.be)(?:\/|$)/i;
    if (/^https?:\/\//i.test(value) || link.test(value)) {
        let url;
        try { url=new URL(link.test(value)?'https://'+value:value); } catch { return null; }
        if (url.username || url.password || url.port || /\s/.test(value)) return null;
        const host=url.hostname;
        let id;
        if (host==='youtu.be' || host==='www.youtu.be') {
            id=url.pathname.match(/^\/([a-zA-Z0-9_-]{11})\/?$/)?.[1];
        } else if (['youtube.com','www.youtube.com','m.youtube.com','music.youtube.com'].includes(host)) {
            id=url.pathname==='/watch' ? url.searchParams.get('v') :
                url.pathname.match(/^\/(?:embed|shorts|live)\/([a-zA-Z0-9_-]{11})\/?$/)?.[1];
        }
        return id && isID.test(id) ? {id} : null;
    }
    if (/^(?:[a-z][a-z0-9+.-]*:|[/.]|www\.|[^\s/]+\.[a-z]{2,}(?:\/|$))/i.test(value)) return null;
    return {search:'https://www.youtube.com/results?search_query='+encodeURIComponent(value)};
}

module.exports=function youtube(snapshot=false) {
    const key=randomBytes(20).toString('hex');
    // Keep the Data API credential in the launcher, never in a guest, URL or Chromium child.
    const apiKey=process.env.YOUTUBE_API_KEY?.trim();
    delete process.env.YOUTUBE_API_KEY;
    let nextSearch=0;
    let channel, web, home, chrome, context, page, search, closing=false, last='', previous=0, lastAt=0;
    const file=path.join(__dirname,'YouTube-Library.json');
    const maxLibraryBytes=512*1024;
    const valid=id=>typeof id==='string' && /^[\w-]{11}$/.test(id);
    function playlistName(value) {
        if (typeof value!=='string') return '';
        const name=value.trim().normalize('NFC');
        return /[\p{Cc}\p{Cs}]/u.test(name) || [...name].length>40 ? '' : name;
    }
    // A list stores membership, while the queue supplies its display order.
    // Rebuilding from the queue also removes duplicates and stale IDs on load.
    function ordered(rows,ids) {
        const members=new Set(ids);
        return rows.filter(row=>members.has(row.id)).map(row=>row.id);
    }
    function title(text) {
        const data=Buffer.alloc(240);
        const n=data.write(String(text||'').replace(/[\u0000-\u001f\u007f]/g,' ').trim(),0,239);
        return data.toString('utf8',0,n);
    }
    let queue=[],playlists=[],current='',revision=0, needsBackup=false;
    if (!snapshot && fs.existsSync(file)) {
        try {
            const info=fs.lstatSync(file);
            if (!info.isFile() || info.size>maxLibraryBytes) throw Error();
            const stored=JSON.parse(fs.readFileSync(file,'utf8'));
            const legacy=Array.isArray(stored);
            const rows=legacy ? stored : stored?.queue;
            const lists=legacy ? [] : stored?.playlists;
            if (!Array.isArray(rows) || !Array.isArray(lists) || (!legacy && stored.version!==2)) throw Error();
            needsBackup=legacy && rows.length>0;
            for (const row of rows.slice(0,100)) {
                if (valid(row?.id) && !queue.some(t=>t.id===row.id))
                    queue.push({id:row.id,alias:typeof row.alias==='string'?title(row.alias):'',
                        title:Date.now()-row.updated<29*86400000?title(row.title):'',
                        updated:Number(row.updated)||0,star:row.star===true});
            }
            const names=new Set();
            for (const list of lists) {
                const name=playlistName(list?.name);
                if (!name || names.has(name) || !Array.isArray(list.ids)) {
                    needsBackup=true;
                    continue;
                }
                names.add(name);
                playlists.push({name,ids:ordered(queue,list.ids)});
            }
        } catch {
            needsBackup=true;
            console.error('Cannot load YouTube-Library.json');
        }
    }
    function save(document) {
        const tmp=file+'.'+randomBytes(8).toString('hex')+'.tmp';
        let created=false;
        try {
            const info=fs.lstatSync(file,{throwIfNoEntry:false});
            if (info && (!info.isFile() || info.size>maxLibraryBytes)) return false;
            const fd=fs.openSync(tmp,'wx',0o600);
            created=true;
            try {
                fs.writeFileSync(fd,document);
                fs.fsyncSync(fd);
            } finally { fs.closeSync(fd); }
            // Preserve a legacy or malformed original at the first change.
            if (needsBackup && info) {
                const backup=file+'.'+Date.now()+'.bak';
                fs.copyFileSync(file,backup,fs.constants.COPYFILE_EXCL);
            }
            fs.renameSync(tmp,file);
            needsBackup=false;
            return true;
        } catch {
            if (created) try { fs.unlinkSync(tmp); } catch {}
            return false;
        }
    }
    function commit(rows,lists,selected) {
        if (lists!==playlists || JSON.stringify(rows)!==JSON.stringify(queue)) {
            const document=JSON.stringify({version:2,queue:rows,playlists:lists});
            if (Buffer.byteLength(document)>maxLibraryBytes) return 2;
            if (!snapshot && !save(document)) return 3;
        }
        queue=rows;
        playlists=lists;
        current=selected;
        revision++;
        return 4;
    }
    function changePlaylist(action,id,label) {
        const name=playlistName(label);
        if (!name) return 2;
        const index=playlists.findIndex(p=>p.name===name);
        const lists=playlists.slice();
        if (action==='createList') {
            if (index>=0) return 2;
            lists.push({name,ids:[]});
        } else if (index<0) return 2;
        else if (action==='deleteList') lists.splice(index,1);
        else {
            if (!valid(id) || !queue.some(row=>row.id===id)) return 2;
            const ids=new Set(lists[index].ids);
            if (!ids.delete(id)) ids.add(id);
            lists[index]={name,ids:ordered(queue,ids)};
        }
        return commit(queue,lists,current);
    }
    function change(action,id,label) {
        if (action==='createList' || action==='deleteList' || action==='inList')
            return changePlaylist(action,id,label);
        if (!valid(id)) return 2;
        const rows=queue.map(t=>({...t}));
        let selected=current;
        const index=rows.findIndex(t=>t.id===id);
        if (action==='play' || action==='add') {
            if (index<0) {
                if (rows.length>=100) return 2;
                rows.push({id,alias:'',title:typeof label==='string'?title(label):'',star:false,updated:Date.now()});
            }
            if (action==='play') selected=id;
        } else if (index<0) return 2;
        else if (action==='star') rows[index].star=!rows[index].star;
        else if (action==='up' || action==='down') {
            const target=index+(action==='up'?-1:1);
            if (target<0 || target>=rows.length) return 4;
            // Selection is by ID. Move the entire record including its star.
            [rows[index],rows[target]]=[rows[target],rows[index]];
        }
        else if (action==='rename') {
            if (typeof label!=='string') return 2;
            const alias=title(label);
            if (!alias && label!=='') return 2;
            if (alias===rows[index].alias) return 4;
            rows[index].alias=alias;
        }
        else if (action==='title' && id===current && typeof label==='string') {
            rows[index].title=title(label);rows[index].updated=Date.now();
        }
        else if (action==='remove') {
            rows.splice(index,1);
            if (current===id) selected='';
        } else return 2;
        const lists=action==='remove' || action==='up' || action==='down'
            ? playlists.map(p=>({name:p.name,ids:ordered(rows,p.ids)})) : playlists;
        return commit(rows,lists,selected);
    }
    function listPacket() {
        const data=Buffer.alloc(12+256*queue.length);
        data.writeUInt32LE(0x31525950); data.writeUInt32LE(5,4); data.writeUInt32LE(queue.length,8);
        queue.forEach((row,i)=>{
            const offset=12+i*256;
            data.write(row.id,offset,11,'ascii');
            data.write(row.alias||row.title||row.id,offset+12,239,'utf8');
            data.writeUInt32LE((row.star?1:0)|(row.id===current?2:0),offset+252);
        });
        return data;
    }
    async function findVideos(query) {
        if (!apiKey || typeof query!=='string' || !parseInput(query)?.search || Date.now()<nextSearch)
            return {status:2};
        nextSearch=Date.now()+1200;
        const url=new URL('https://youtube.googleapis.com/youtube/v3/search');
        url.search=new URLSearchParams({part:'snippet',type:'video',q:query.trim(),maxResults:'12',
            videoEmbeddable:'true',relevanceLanguage:'ko',safeSearch:'strict',
            fields:'items(id/videoId,snippet(title,channelTitle))'});
        try {
            const response=await fetch(url,{headers:{'X-Goog-Api-Key':apiKey},redirect:'error',signal:AbortSignal.timeout(8000)});
            if (!response.ok) return {status:3};
            const {items}=await response.json();
            const results=items.filter(t=>valid(t?.id?.videoId)&&t.snippet?.title).slice(0,12).map(t=>({
                id:t.id.videoId,title:title(t.snippet.title),channel:title(t.snippet.channelTitle)
            }));
            return {status:4,results};
        } catch {return {status:3};}
    }
    async function api(req,res) {
        if (req.headers.origin!==new URL(home).origin || req.headers['content-type']!=='application/json')
            return res.writeHead(403).end();
        let body='';
        req.setEncoding('utf8');
        for await (const chunk of req) {
            body+=chunk;
            if (body.length>2048) return res.writeHead(413).end();
        }
        const {action,id,label,query}=JSON.parse(body);
        const result=action==='search'?await findVideos(query):
            {status:action==='read'?4:change(action,id,label)};
        const response={...result,queue,playlists,current,revision,canSearch:!!apiKey};
        res.writeHead(200,{'Content-Type':'application/json','Cache-Control':'no-store'});
        res.end(JSON.stringify(response));
    }
    async function servePage() {
        if (home) return;
        const html=fs.readFileSync(path.join(__dirname,'youtube.html'),'utf8')
            .replace('/*PARSER*/',()=>parseInput.toString());
        web=http.createServer((req,res)=>{
            if (!home || req.headers.host!==new URL(home).host || req.url!=='/'+key) {
                res.writeHead(404).end(); return;
            }
            if (req.method==='POST') return api(req,res).catch(()=>res.writeHead(400).end());
            if (req.method!=='GET') return res.writeHead(405).end();
            res.writeHead(200,{
                'Content-Type':'text/html; charset=utf-8', 'Cache-Control':'no-store',
                'X-Frame-Options':'DENY', 'X-Content-Type-Options':'nosniff',
                'Referrer-Policy':'strict-origin-when-cross-origin',
                'Content-Security-Policy':"default-src 'none'; connect-src 'self'; script-src 'unsafe-inline' https://www.youtube.com https://s.ytimg.com; frame-src https://www.youtube.com; style-src 'unsafe-inline'; img-src data:; base-uri 'none'; form-action 'none'; frame-ancestors 'none'"
            });
            res.end(html);
        });
        const port=await listen(web);
        home='http://'+HOST+':'+port+'/'+key;
    }
    async function open(raw) {
        if (raw==='@list') return listPacket();
        if (raw.startsWith('@')) {
            const command=raw.match(/^@(add|star|remove|up|down) (.+)$/);
            if (!command) return 2;
            if (command[1]==='up' || command[1]==='down') return change(command[1],command[2]);
            return change(command[1],parseInput(command[2])?.id);
        }
        const item=parseInput(raw);
        if (!item) return 2;
        // Coalesce button bounce and avoid spawning repeated browser windows.
        const now=Date.now();
        if (now-lastAt<1000) return last===raw ? previous : 3;
        lastAt=now;
        last=raw;
        previous=3;
        try {
            await servePage();
            if (!chrome?.isConnected() || !context) {
                chrome=await chromium.launch({channel:'chrome',headless:snapshot,chromiumSandbox:true,
                    ignoreDefaultArgs:snapshot?[]:['--mute-audio'],timeout:10000,
                    args:['--disable-notifications','--window-size=1060,860']});
                if (closing) { await chrome.close(); return 3; }
                context=await chrome.newContext({viewport:null,locale:'ko-KR',acceptDownloads:false,permissions:[]});
                page=search=null;
            }
            if (!page || page.isClosed() || (page.url().split('#')[0]!==home && page.url()!=='about:blank')) {
                current=''; revision++;
                const tab=page=await context.newPage();
                tab.on('close',()=>{if(page===tab){current=''; revision++;}});
            }
            if (item.id) {
                const status=change('play',item.id);
                if (status!==4) return status;
            }
            if (page.url().split('#')[0]!==home) await page.goto(home,{waitUntil:'domcontentloaded',timeout:8000});
            // Always leave the player tab beside keyless search results for pasting a link.
            if (item.search && !apiKey) {
                if (!search || search.isClosed()) search=await context.newPage();
                await search.goto(item.search,{waitUntil:'commit',timeout:9000});
                await search.bringToFront();
            } else {
                if (item.search) {
                    const destination=home+'#'+encodeURIComponent(raw.trim());
                    await page.goto(destination,{waitUntil:'commit',timeout:8000});
                }
                await page.bringToFront();
            }
            previous=item.search?1:0;
            if (snapshot) console.log('YouTube Chrome window ready',previous);
            return previous;
        } catch (e) {
            if (snapshot) console.error('YouTube launch failed',e.name);
            return 3;
        }
    }
    async function receive(socket) {
        const decoder=new TextDecoder('utf-8',{fatal:true});
        let pending=Buffer.alloc(0);
        for await (const chunk of socket) {
            pending=Buffer.concat([pending,chunk]);
            while (pending.length>=8) {
                const length=pending.readUInt32LE(4);
                const bad=pending.readUInt32LE(0)!==0x31545950 || length>1024;
                if (!bad && pending.length<8+length) break;
                let status=2;
                if (!bad) {
                    try { status=await open(decoder.decode(pending.subarray(8,8+length))); }
                    catch { status=2; }
                    pending=pending.subarray(8+length);
                }
                const packet=Buffer.isBuffer(status)?status:Buffer.alloc(8);
                if (!Buffer.isBuffer(status)) {
                    packet.writeUInt32LE(0x31525950,0);
                    packet.writeUInt32LE(status,4);
                }
                await new Promise((resolve,reject)=>socket.write(packet,e=>e?reject(e):resolve()));
                if (bad) return;
            }
        }
    }
    const server=net.createServer(socket=>{
        if (channel || closing) return socket.destroy();
        channel=socket;
        server.close();
        socket.setNoDelay(true);
        if (snapshot) console.log('YouTube transport connected');
        receive(socket).finally(()=>socket.destroy()).catch(()=>{});
    });
    function listen(s) {
        return new Promise((resolve,reject)=>{
            s.once('error',reject);
            s.listen(0,HOST,()=>resolve(s.address().port));
        });
    }
    return {
        listen:()=>listen(server),
        async close(){
            closing=true;
            if (server.listening) server.close();
            channel?.destroy();
            if (web?.listening) { web.close(); web.closeAllConnections(); }
            if (chrome) await chrome.close().catch(()=>{});
        }
    };
};
