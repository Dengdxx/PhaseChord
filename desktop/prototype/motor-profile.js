/** 电机手册档案交互原型：字段可以缺失、重名或自定义；本页数据仅存内存。 */
(() => {
  'use strict';
  const copy = value => JSON.parse(JSON.stringify(value));
  const blank = () => ({id:'',name:'',manufacturer:'',model:'',revision:'',source_title:'',source_path:'',notes:'',fields:[]});
  const demo = () => ({...blank(),name:'字段差异演示（非实物）',source_title:'原型演示数据',
    notes:'只演示缺项、文本范围与同名多条件，不代表实际电机规格。',fields:[
      {name:'工作电压',value:'8–16',unit:'V',notes:'示例范围',page:''},
      {name:'电阻',value:'5.1',unit:'Ω',notes:'示例：线间',page:''},
      {name:'电阻',value:'2.55',unit:'Ω',notes:'示例：每相',page:''},
      {name:'绕组接法',value:'星形',unit:'',notes:'文本值，单位可空',page:''}
    ]});
  // 档案模型不认识控制参数键；只校验资料结构，不补齐任何厂家缺项。
  const model = {
    normalize(raw) {
      if (!raw || typeof raw !== 'object' || typeof raw.name !== 'string' || (raw.fields !== undefined && !Array.isArray(raw.fields))) throw new Error('不是电机手册档案。');
      const p = blank();
      for (const key of Object.keys(p).filter(k=>k!=='fields')) {
        if (raw[key] !== undefined && typeof raw[key] !== 'string') throw new Error(key+' 应为文本。');
        p[key] = raw[key] || '';
      }
      p.fields = (raw.fields || []).map((field,index) => {
        const row = {};
        for (const key of ['name','value','unit','notes','page']) {
          if (field[key] !== undefined && typeof field[key] !== 'string') throw new Error('第 '+(index+1)+' 行应保留文本原值。');
          row[key] = field[key] || '';
        }
        return row;
      });
      return p;
    },
    validate(profile) {
      if (!profile.name.trim()) return '请填写档案名。';
      const bad = profile.fields.findIndex(f=>!f.name.trim() || !f.value.trim());
      return bad < 0 ? '' : '第 '+(bad+1)+' 行请填写参数原名和原始值；手册未给出的项目可删除。';
    },
    save(library,profile,id) {
      const p = copy(profile); p.id = p.id || id;
      const next = library.map(item=>item.id===p.id?p:item);
      if (!next.some(item=>item.id===p.id)) next.push(p);
      return {library:next,profile:p};
    }
  };
  let library = [], selected = '', draft = blank(), dirty = false, example = null, message = '原型演练：刷新页面恢复示例，Qt 版保存到本机。';
  let dialog = null;
  const seed = fetch('../assets/motor_profiles/2804-a0.json').then(r=>r.json()).then(data=> {
    const p = model.normalize(data.profile); example=copy(p); library=[p]; selected=p.id; draft=copy(p);
    if (dialog?.open) render();
  }).catch(()=>{ message='2804 示例尚未加载，可先新建档案。'; });
  function esc(value) { return String(value??'').replace(/[&<>"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'})[c]); }
  function status(error=false) {
    const el=document.getElementById('mp-status'); if (!el) return;
    el.textContent=dirty?'尚未保存的本机草稿':message; el.toggleAttribute('data-error',error);
  }
  function metadata(key,label,wide=false) {
    return `<label class="${wide?'mp-wide':''}">${label}<input data-mp-meta="${key}" value="${esc(draft[key])}"></label>`;
  }
  function render() {
    dialog.innerHTML=`<header class="mp-head"><div><h2 id="mp-title">电机手册档案</h2><p>只录手册已有的固有参数，保留名称、原值、单位与条件；选择档案仅切换资料参考。</p></div><button aria-label="关闭电机档案" data-mp-action="close">×</button></header>
    <div class="mp-layout"><aside class="mp-list" aria-label="本机电机档案">${library.map(p=>`<button data-mp-select="${esc(p.id)}" ${selected===p.id?'aria-current="true"':''}><strong>${esc(p.name)}</strong><small>${esc([p.manufacturer,p.model,p.revision].filter(Boolean).join(' · '))}</small><small>${p.fields.length} 项手册参数</small></button>`).join('')||'<p class="mp-empty">尚无档案</p>'}</aside>
    <section class="mp-editor"><div class="mp-tools"><button data-mp-action="new">新建档案</button><button data-mp-action="import">导入 JSON</button><button data-mp-action="export">导出 JSON</button><button data-mp-action="delete" ${selected?'':'disabled'}>删除档案</button></div>
    <div class="mp-metadata">${metadata('name','档案名')}${metadata('manufacturer','厂家（可空）')}${metadata('model','型号（可空）')}${metadata('revision','手册版本（可空）')}${metadata('source_title','手册名称／来源（可空）')}${metadata('source_path','本机手册路径（可空）')}${metadata('notes','档案备注',true)}</div>
    <div class="mp-table-wrap"><table class="mp-table"><thead><tr><th>参数原名</th><th>原始值／范围／文本</th><th>原始单位</th><th>条件／原文备注</th><th>页码</th><th></th></tr></thead><tbody>${draft.fields.map((f,i)=>`<tr>${['name','value','unit','notes','page'].map(k=>`<td><textarea rows="1" aria-label="第${i+1}行${({name:'参数名',value:'原始值',unit:'单位',notes:'条件备注',page:'页码'})[k]}" data-mp-row="${i}" data-mp-field="${k}">${esc(f[k])}</textarea></td>`).join('')}<td><button aria-label="删除第${i+1}行" data-mp-remove="${i}">×</button></td></tr>`).join('')}</tbody></table>${draft.fields.length?'':'<p class="mp-empty">手册给出什么就添加什么，没有的参数不占空行。</p>'}</div>
    <button class="mp-add" data-mp-action="add">＋ 添加手册参数</button></section></div>
    <footer class="mp-foot"><span id="mp-status"></span><button data-mp-action="close">关闭</button><button class="primary" data-mp-action="save">保存档案</button></footer>
    <div class="mp-demo"><small>原型情景：</small><button data-mp-action="sample">2804 手册</button><button data-mp-action="partial">厂家只给部分参数</button><button data-mp-action="custom">同名参数与文本值</button><small>演练数据仅在本页内存；本流程不发送 MCU 命令。</small></div>`;
    status();
  }
  function abandon() { return !dirty || confirm('放弃尚未保存的档案草稿？'); }
  function discard() { draft=copy(library.find(p=>p.id===selected)||blank());dirty=false; }
  async function open() {
    await seed;
    if (!dialog) { dialog=document.createElement('dialog');dialog.id='motor-profile-dialog';dialog.setAttribute('aria-labelledby','mp-title');document.body.append(dialog);
      dialog.addEventListener('cancel',e=>{if(!abandon())e.preventDefault();else discard();}); }
    render(); if(!dialog.open)dialog.show();
  }
  document.addEventListener('input',e=> {
    if (e.target.dataset.mpMeta) draft[e.target.dataset.mpMeta]=e.target.value;
    else if (e.target.dataset.mpField) draft.fields[Number(e.target.dataset.mpRow)][e.target.dataset.mpField]=e.target.value;
    else return;
    dirty=true;status();
  });
  document.addEventListener('click',async e=> {
    if(e.target.closest('[data-motor-profile-open]')) {open();return;}
    const selectedButton=e.target.closest('[data-mp-select]');
    if(selectedButton) {if(!abandon())return;selected=selectedButton.dataset.mpSelect;draft=copy(library.find(p=>p.id===selected));dirty=false;render();return;}
    const remove=e.target.closest('[data-mp-remove]');
    if(remove) {draft.fields.splice(Number(remove.dataset.mpRemove),1);dirty=true;render();return;}
    const action=e.target.closest('[data-mp-action]')?.dataset.mpAction;if(!action)return;
    if(action==='close') {if(abandon()){discard();dialog.close();}return;}
    if(action==='add') {draft.fields.push({name:'',value:'',unit:'',notes:'',page:''});dirty=true;render();return;}
    if(action==='new') {if(!abandon())return;selected='';draft=blank();dirty=false;message='新档案：各厂家字段可以不同。';render();return;}
    if(action==='sample') {if(!abandon())return;await seed;draft=copy(example||blank());selected=draft.id;dirty=false;render();return;}
    if(action==='partial' || action==='custom') {if(!abandon())return;draft=demo();if(action==='partial'){draft.name='部分字段演示（非实物）';draft.fields=draft.fields.slice(0,1);}selected='';dirty=true;render();return;}
    if(action==='save') {
      const error=model.validate(draft);if(error){dirty=false;message=error;status(true);dirty=true;return;}
      const saved=model.save(library,draft,crypto.randomUUID());library=saved.library;draft=saved.profile;selected=draft.id;dirty=false;message='已保存到演练档案库 · '+draft.fields.length+' 项，未生成缺失参数。';render();return;
    }
    if(action==='delete') {if(!selected||!confirm('删除本页演练档案“'+draft.name+'”？'))return;library=library.filter(p=>p.id!==selected);selected=library[0]?.id||'';draft=selected?copy(library[0]):blank();dirty=false;message='演练档案已删除。';render();return;}
    if(action==='export') {
      const error=model.validate(draft);if(error){message=error;dirty=false;status(true);dirty=true;return;}
      const data=JSON.stringify({schema_version:1,profile:draft},null,2);
      const a=document.createElement('a');a.href=URL.createObjectURL(new Blob([data],{type:'application/json'}));a.download='motor-profile.json';a.click();URL.revokeObjectURL(a.href);return;
    }
    if(action==='import') {
      if(!abandon())return;discard();const input=document.createElement('input');input.type='file';input.accept='.json,application/json';
      input.onchange=async()=>{try {const raw=JSON.parse(await input.files[0].text());if(raw.schema_version!==1)throw new Error('不支持的档案版本。');const profile=model.normalize(raw.profile);profile.id='';const error=model.validate(profile);if(error)throw new Error(error);const saved=model.save(library,profile,crypto.randomUUID());library=saved.library;draft=saved.profile;selected=draft.id;dirty=false;message='已作为新档案导入演练资料库。';render();}catch(error){message=error.message;dirty=false;status(true);}};input.click();
    }
  });
  window.MotorProfiles={open};
})();
