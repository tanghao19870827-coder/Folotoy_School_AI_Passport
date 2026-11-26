const assert = require('assert');
const fs = require('fs');
const vm = require('vm');
const html = fs.readFileSync('main/badge_portal.html', 'utf8');
const handler = html.slice(html.indexOf(" $('save').onclick=async()=>"), html.indexOf("$('reload').onclick="));
assert(handler.includes('/api/config') && handler.includes('/api/network'));

async function run(responses) {
  const elements = {};
  function $(id) {
    if (!elements[id]) elements[id] = {value:'', dataset:{}, checked:false};
    return elements[id];
  }
  $('ssid').value = 'test'; $('place').value = 'Macau';
  const messages=[];
  const context = {$, keys:[], showStep(){}, msg:(message)=>messages.push(message),
    setTimeout:fn=>fn(), Promise, Number,
    fetch:async url=>{
      if (url === '/api/status') throw new Error('Failed to fetch');
      const result = responses[url];
      if (result === 'disconnect') throw new Error('Failed to fetch');
      return {ok: result !== 'error', text:async()=> 'server error'};
    }};
  vm.runInNewContext(handler, context);
  await $('save').onclick();
  return messages[messages.length-1];
}
(async()=>{
  assert.match(await run({'/api/config':'ok','/api/network':'ok'}), /设置已保存/);
  assert.match(await run({'/api/config':'ok','/api/network':'disconnect'}), /个人资料已保存，网络设置尚未确认/);
  assert.match(await run({'/api/config':'disconnect'}), /个人资料保存未确认/);
  console.log('Portal save status handling: PASS');
})().catch(e=>{console.error(e);process.exitCode=1});
