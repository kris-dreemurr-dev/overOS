R"JS(
var window=this,self=this,console={log:function(){},warn:function(){},error:function(){}};
var navigator={userAgent:'Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 overWeb/1.0',
 platform:'Linux x86_64',language:'ru-RU',languages:['ru-RU','en'],onLine:true};
var performance={now:_now}, innerWidth=_width, innerHeight=_height;
var screen={width:innerWidth,height:innerHeight,availWidth:innerWidth,availHeight:innerHeight};
(function(w,find,access,tree,now,schedule,nav){
 var cache={},timers={},serial=0,count=0;
 function arm(){
  var min=-1;
  Object.keys(timers).forEach(function(k){var t=timers[k].due;if(min<0||t<min)min=t;});
  schedule(min);
 }
 w.setTimeout=function(fn,delay){
  if(typeof fn!=='function')throw new TypeError('callback required');
  if(count>=64)throw new RangeError('timer limit');
  var id=++serial;
  timers[id]={fn:fn,due:now()+Math.max(0,Math.min(+delay||0,3600000)),args:[].slice.call(arguments,2)};
  count++;arm();return id;
 };
 w.clearTimeout=function(id){if(Object.prototype.hasOwnProperty.call(timers,id)){delete timers[id];count--;arm();}};
 w._tick=function(){
  var time=now(),ids=Object.keys(timers);
  for(var i=0;i<ids.length;i++){
   var t=timers[ids[i]];if(!t||t.due>time)continue;
   clearTimeout(ids[i]);t.fn.apply(w,t.args);
  }
  arm();
 };
 function events(obj){
  var handlers=Object.create(null);
  obj.addEventListener=function(k,cb){
   if(!cb)return;
   var arr=handlers[k]||(handlers[k]=[]);if(arr.indexOf(cb)<0&&arr.length<64)arr.push(cb);
  };
  obj.removeEventListener=function(k,cb){
   var arr=handlers[k],i=arr?arr.indexOf(cb):-1;if(i>=0)arr.splice(i,1);
  };
  obj.dispatchEvent=function(ev){
   if(!ev.target)ev.target=this;ev.currentTarget=this;
   var arr=(handlers[ev.type]||[]).slice(),fn=this['on'+ev.type];
   if(typeof fn==='function'&&fn.call(this,ev)===false)ev.preventDefault();
   for(var j=0;j<arr.length;j++){
    if(typeof arr[j]==='function')arr[j].call(this,ev);else arr[j].handleEvent(ev);
   }
   if(ev.bubbles&&!ev.stopped&&this.parentNode)this.parentNode.dispatchEvent(ev);
   return !ev.defaultPrevented;
  };
  return obj;
 }
 w.Event=function(k,opt){
  this.type=k;this.bubbles=!!(opt&&opt.bubbles);this.defaultPrevented=false;
  this.preventDefault=function(){this.defaultPrevented=true;};
  this.stopPropagation=function(){this.stopped=true;};
 };
 events(w);
 function query(root,sel,all){
  var indexes=find(String(sel),root,all);
  return all?indexes.map(node):node(indexes[0]);
 }
 function selectors(obj,i){
  obj.querySelector=function(s){return query(i,s,false);};
  obj.querySelectorAll=function(s){return query(i,s,true);};
  obj.getElementsByTagName=function(s){return query(i,String(s).toLowerCase(),true);};
  obj.getElementsByClassName=function(s){return query(i,'.'+s,true);};
  return obj;
 }
 function node(i){
  if(i==null||i<0)return null;
  if(cache[i])return cache[i];
  var n=cache[i]=selectors(events({
   _id:i,nodeType:1,ownerDocument:document,
   get tagName(){return access(i,'@tag').toUpperCase();},
   get nodeName(){return this.tagName;},
   get parentElement(){return node(tree('parent',i));},
   get parentNode(){return this.parentElement||(i===0?document:null);},
   get children(){return tree('children',i).map(node);},
   get firstElementChild(){return this.children[0]||null;},
   getAttribute:function(k){return access(i,String(k));},
   hasAttribute:function(k){return this.getAttribute(k)!==null;},
   setAttribute:function(k,v){access(i,String(k),String(v));},
   appendChild:function(child){tree('append',i,child._id);return child;},
   removeChild:function(child){tree('remove',i,child._id);return child;},
   click:function(){this.dispatchEvent(new Event('click',{bubbles:true}));}
  }),i);
  ['textContent','innerText','className','id','value','name','type','href','src','title'].forEach(function(k){
    var a=k==='className'?'class':k==='innerText'?'textContent':k;
    Object.defineProperty(n,k,{get:function(){return access(i,a)||'';},set:function(v){access(i,a,String(v));}});
  });
  n.classList={
   contains:function(k){return n.className.split(/\s+/).indexOf(k)>=0;},
   add:function(k){if(!this.contains(k))n.className=(n.className+' '+k).trim();},
   remove:function(k){n.className=n.className.split(/\s+/).filter(function(v){return v!==k;}).join(' ');},
   toggle:function(k){if(this.contains(k))this.remove(k);else this.add(k);return this.contains(k);}
  };
  return n;
 }
 var match=/^([^:]+:)\/\/([^\/\?#]+)([^\?#]*)(\?[^#]*)?(#.*)?$/.exec(_url)||[];
 var loc={get href(){return _url;},set href(u){nav(String(u));},assign:function(u){nav(String(u));},
 replace:function(u){nav(String(u));},toString:function(){return this.href;},protocol:match[1]||'',
 host:match[2]||'',hostname:(match[2]||'').split(':')[0],pathname:match[3]||'/',search:match[4]||'',hash:match[5]||''};
 loc.origin=loc.protocol+'//'+loc.host;
 Object.defineProperty(w,'location',{get:function(){return loc;},set:function(v){loc.assign(v);}});
 w.document=selectors(events({
  nodeType:9,parentNode:w,defaultView:w,URL:_url,readyState:'loading',visibilityState:'visible',hidden:false,
  get location(){return loc;},set location(v){loc.assign(v);},
  getElementById:function(id){return query(-1,'#'+id,false);},
  createElement:function(tag){return node(tree('create',-1,String(tag).toLowerCase()));},
  get documentElement(){return node(0);},get body(){return this.querySelector('body');},
  get head(){return this.querySelector('head');},get forms(){return this.querySelectorAll('form');},
  get title(){var t=this.querySelector('title');return t?t.textContent:'';},
  set title(v){var t=this.querySelector('title');if(!t&&this.head)t=this.head.appendChild(this.createElement('title'));if(t)t.textContent=v;},
  _ready:function(){this.readyState='interactive';this.dispatchEvent(new Event('DOMContentLoaded',{bubbles:true}));
    this.readyState='complete';w.dispatchEvent(new Event('load'));}
 }),-1);
 w.Image=function(width,height){var img=document.createElement('img');if(width!=null)img.width=width;if(height!=null)img.height=height;return img;};
 w._event=function(i,k){return node(i).dispatchEvent(new Event(k,{bubbles:true}));};
})(window,_find,_access,_tree,_now,_schedule,_nav);
)JS"
