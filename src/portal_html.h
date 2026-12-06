// Página del portal de configuración que sirve la placa (http://192.168.4.1).
// Autocontenida: el celular está conectado a la red de la placa y no tiene internet.
// Envía el mismo JSON que la página de USB (docs/index.html) con POST /save.
#pragma once
#include <pgmspace.h>

static const char PORTAL_HTML[] PROGMEM = R"HTML(<!DOCTYPE html>
<html lang="es"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>CuantoFalta</title>
<style>
body{font:16px/1.4 system-ui,sans-serif;max-width:560px;margin:0 auto;padding:12px}
h1{font-size:1.25rem} h2{font-size:1.05rem;margin:1.2rem 0 .3rem}
label{display:block;font-size:.85rem;margin:6px 0 2px}
input{width:100%;box-sizing:border-box;padding:9px;font-size:1rem}
button{padding:9px 12px;font-size:1rem;border-radius:8px;border:1px solid #888;background:#eee}
button.p{background:#0a7d3e;color:#fff;border-color:#0a7d3e;width:100%;margin-top:14px}
.r{display:flex;gap:6px;align-items:flex-end;margin:6px 0}.r>div{flex:1}
.n{font-size:.8rem;opacity:.7;margin-top:8px} small{opacity:.75}
#m{margin-top:10px;font-weight:600}.ok{color:#0a7d3e}.er{color:#c0262d}
</style></head><body>
<h1>CuantoFalta: configuración</h1>
<h2>Redes WiFi <small>(hasta 5, en orden de prioridad)</small></h2>
<div id="w"></div>
<button type="button" id="aw">+ Agregar red</button>
<h2>Paraderos <small>(hasta 5)</small></h2>
<div id="s"></div>
<button type="button" id="as">+ Agregar paradero</button>
<p><small>Paradero: código del letrero (ej. PA433). Recorridos: hasta 5, separados por coma (ej. 509,506); vacío = todos.
No se rellenan los datos actuales: ingresa todo de nuevo.</small></p>
<button type="button" class="p" id="go">Guardar y reiniciar</button>
<div id="m" role="status"></div>
<script>
var $=function(i){return document.getElementById(i)};
function msg(t,c){$('m').textContent=t;$('m').className=c||''}
function cnt(c){return document.querySelectorAll('.'+c).length}
function renum(){var a=document.querySelectorAll('.w');
 for(var i=0;i<a.length;i++){a[i].querySelector('.n').textContent='Red '+(i+1)+(i?'':' (prioridad más alta)')}
 $('aw').disabled=a.length>=5;$('as').disabled=cnt('s')>=5}
function addW(){if(cnt('w')>=5)return;var d=document.createElement('div');d.className='w';
 d.innerHTML='<div class="n"></div><div class="r"><div><label>SSID</label><input class="ss" maxlength="32" autocapitalize="off"></div>'+
 '<div><label>Clave</label><input class="pw" type="password" maxlength="63"></div>'+
 '<button type="button" class="u">&uarr;</button><button type="button" class="x">&#10005;</button></div>';
 d.querySelector('.u').onclick=function(){if(d.previousElementSibling)d.parentNode.insertBefore(d,d.previousElementSibling);renum()};
 d.querySelector('.x').onclick=function(){if(cnt('w')>1){d.remove();renum()}};
 $('w').appendChild(d);renum()}
function addS(){if(cnt('s')>=5)return;var d=document.createElement('div');d.className='s';
 d.innerHTML='<div class="r"><div><label>Paradero</label><input class="c" maxlength="10" placeholder="PA433" autocapitalize="characters"></div>'+
 '<div><label>Recorridos</label><input class="b" maxlength="44" placeholder="509,506"></div>'+
 '<button type="button" class="x">&#10005;</button></div>';
 d.querySelector('.x').onclick=function(){if(cnt('s')>1){d.remove();renum()}};
 $('s').appendChild(d);renum()}
$('aw').onclick=addW;$('as').onclick=addS;addW();addS();
var A=/^[A-Za-z0-9]+$/;
function build(){var w=[],s=[],i,e,ss,pw;
 var a=document.querySelectorAll('.w');
 for(i=0;i<a.length;i++){ss=a[i].querySelector('.ss').value;pw=a[i].querySelector('.pw').value;
  if(ss.length<1||ss.length>32)throw 'Red '+(i+1)+': el SSID debe tener entre 1 y 32 caracteres';
  w.push({ssid:ss,pass:pw})}
 a=document.querySelectorAll('.s');
 for(i=0;i<a.length;i++){var c=a[i].querySelector('.c').value.trim().toUpperCase();
  if(c.length<2||c.length>10||!A.test(c))throw 'Paradero inválido: "'+c+'"';
  var b=a[i].querySelector('.b').value.split(',').map(function(x){return x.trim()}).filter(Boolean);
  if(b.length>5)throw 'Máximo 5 recorridos por paradero ('+c+')';
  for(var j=0;j<b.length;j++)if(b[j].length>8||!A.test(b[j]))throw 'Recorrido inválido: "'+b[j]+'"';
  s.push({code:c,buses:b})}
 return {wifis:w,stops:s}}
$('go').onclick=function(){var cfg;try{cfg=build()}catch(e){msg(e,'er');return}
 $('go').disabled=true;msg('Guardando…');
 fetch('/save',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(cfg)})
 .then(function(r){return r.json()}).then(function(r){
  if(r.ok)msg('Guardado. La placa se reinicia y conectará a tu WiFi. Puedes cerrar esta página.','ok');
  else{msg('La placa rechazó la configuración: '+r.error,'er');$('go').disabled=false}})
 .catch(function(){msg('Sin respuesta de la placa. Si se reinició, ya se guardó.','er');$('go').disabled=false})};
</script></body></html>)HTML";
