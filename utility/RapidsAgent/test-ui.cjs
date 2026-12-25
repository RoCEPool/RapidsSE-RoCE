let fs=require('fs'),assert=require('assert'),vm=require('vm')
let els={},get=k=>els[k]??={value:'',innerHTML:'',textContent:''}
get('window').value='300';get('progress').value='5'
let ctx={document:{getElementById:get},setInterval(){},console}
const run=s=>vm.runInNewContext(s,ctx)
run(fs.readFileSync('RapidsAgent_250.html','utf8').split('<script>')[1].split('</script>')[0])
console.log(get('scope').textContent,get('stats').innerHTML.slice(0,230))
assert.equal(run('rows.length'),250)
get('progress').value='100';run('render()')
assert.equal(run("rows.filter(r=>r[2]==='Failed').length"),7)
for(let i=1;i<=50;i++){
 get('user').value='U'+String(i).padStart(2,'0');run('render()')
 assert.equal(run('rows.length'),5)
 assert(run('rows.every(r=>r[0]===$("user").value)'))
}
get('name').value='Plan';run('render()');assert.equal(run('rows.length'),1)
console.log('PASS: 250 cells, terminal failures, 50 filters, search')
