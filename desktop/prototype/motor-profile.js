/** 电机手册档案交互原型：字段可以缺失、重名或自定义；本页数据仅存内存。 */
(() => {
  'use strict';
  const copy = value => JSON.parse(JSON.stringify(value));
  const blank = () => ({id:'',name:'',manufacturer:'',model:'',revision:'',source_title:'',source_path:'',notes:'',fields:[]});
  // file:// 下 fetch 受同源限制时仍可展示完整 2804 示例，经 HTTP 服务加载后自动升级为完整 JSON。
  const fallback2804 = () => ({
    id: '28040000-0000-4000-8000-000000000001',
    name: '2804 A0（手册）',
    manufacturer: 'M创动力工坊',
    model: '2804',
    revision: 'A0',
    source_title: '规格书2804电机A0版.pdf',
    source_path: '',
    notes: '厂家手册原始资料，非本板实测或运行配置',
    fields: [
      {name:'型号',value:'2804',unit:'',notes:'支持 FOC、SPWM、SVPWM、方波等',page:'2'},
      {name:'适用电压',value:'7.4-16',unit:'VDC',notes:'额定电压 12V，瞬时最大电压可以 20V',page:'2'},
      {name:'槽极数',value:'12N14P',unit:'',notes:'槽数 12，极数 14，极对数：7',page:'2'},
      {name:'绕线电阻',value:'5.1',unit:'Ω',notes:'',page:'2'},
      {name:'相电阻 Rs',value:'2.55',unit:'Ω',notes:'',page:'2'},
      {name:'额定电流',value:'0.5',unit:'A',notes:'',page:'2'},
      {name:'最大电流',value:'2',unit:'A',notes:'',page:'2'},
      {name:'KV 值',value:'220',unit:'RPM/V',notes:'',page:'2'},
      {name:'Ke 值',value:'0.0434',unit:'V/(rad/s)',notes:'空载反电动势常数 Ke，理想电机中扭矩常数 Kt=Ke，Nm/A',page:'2'},
      {name:'相电感 Ls',value:'0.86',unit:'mH',notes:'',page:'2'},
      {name:'磁链 Flux',value:'0.0035',unit:'Wb',notes:'',page:'2'},
      {name:'绕线结构',value:'星形接法',unit:'',notes:'',page:'2'}
    ]
  });
  const sample4310 = () => ({
    id: '43100000-0000-4000-8000-000000000002',
    name: '4310 关节模组（示例）',
    manufacturer: '示范电机',
    model: '4310-V2',
    revision: 'Rev B',
    source_title: '4310一体化关节参数手册.pdf',
    source_path: '',
    notes: '异构厂家字段示例：包含减速比与编码器位数等不同厂家原始名称',
    fields: [
      {name:'电机类型',value:'外转子永磁同步',unit:'',notes:'中空走线结构',page:'1'},
      {name:'额定母线',value:'24',unit:'VDC',notes:'工作范围 12–48 VDC',page:'1'},
      {name:'减速比',value:'9:1',unit:'',notes:'行星减速箱，出轴侧计量',page:'2'},
      {name:'极对数',value:'14',unit:'对极',notes:'28 极 24 槽（电机侧）',page:'2'},
      {name:'额定转矩（出轴）',value:'3.2',unit:'N·m',notes:'连续工作温升 ≤ 65 K',page:'3'},
      {name:'峰值转矩（出轴）',value:'9.5',unit:'N·m',notes:'短时 ≤ 3 s',page:'3'},
      {name:'线电阻 Rs-line',value:'0.32',unit:'Ω',notes:'25 ℃ 实测均值',page:'3'},
      {name:'编码器分辨率',value:'14',unit:'bit',notes:'单圈磁编（SPI）',page:'4'}
    ]
  });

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

  let example = fallback2804();
  let extraExample = sample4310();
  let library = [copy(example), copy(extraExample)];
  let selected = example.id;
  let draft = copy(example);
  let dirty = false;
  let filterText = '';
  let message = '本页数据仅存当前原型内存，Qt 版保存到本机。';

  fetch('../assets/motor_profiles/2804-a0.json').then(r=>r.json()).then(data=> {
    const p = model.normalize(data.profile);
    example = copy(p);
    if (!dirty) {
      library = [p, copy(extraExample)];
      selected = library.some(item => item.id === selected) ? selected : p.id;
      draft = copy(library.find(item => item.id === selected) || p);
      rerender();
    }
  }).catch(()=>{});

  function esc(value) { return String(value??'').replace(/[&<>"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'})[c]); }
  function status(error=false) {
    const el=document.getElementById('mp-status'); if (!el) return;
    el.textContent=dirty?'尚未保存的本机草稿':message; el.title=el.textContent; el.toggleAttribute('data-error',error);
  }
  function metadata(key,label,wide=false) {
    return `<label class="${wide?'mp-wide':''}">${label}<input data-mp-meta="${key}" value="${esc(draft[key])}"></label>`;
  }
  function visibleRows() {
    const q = filterText.trim().toLowerCase();
    return draft.fields
      .map((f, origIdx) => ({ f, origIdx }))
      .filter(({ f }) => !q || [f.name, f.value, f.unit, f.notes].some(s => (s || '').toLowerCase().includes(q)));
  }
  function tableRowsHtml(rows) {
    return rows.map(({ f, origIdx }) => `<tr>${['name','value','unit','notes','page'].map(k=>`<td><textarea rows="1" aria-label="第${origIdx+1}行${({name:'参数名',value:'原始值',unit:'单位',notes:'条件备注',page:'页码'})[k]}" data-mp-row="${origIdx}" data-mp-field="${k}">${esc(f[k])}</textarea></td>`).join('')}<td><button type="button" aria-label="删除第${origIdx+1}行" data-mp-remove="${origIdx}">×</button></td></tr>`).join('');
  }
  function patchFilteredRows() {
    const rows = visibleRows();
    const tbody = document.getElementById('mp-tbody');
    const emptyEl = document.getElementById('mp-empty-hint');
    const countEl = document.getElementById('mp-filter-count');
    if (tbody) tbody.innerHTML = tableRowsHtml(rows);
    if (countEl) countEl.textContent = filterText.trim() ? `显示 ${rows.length} / ${draft.fields.length} 项` : `共 ${draft.fields.length} 项`;
    if (emptyEl) {
      emptyEl.hidden = rows.length > 0;
      emptyEl.textContent = draft.fields.length ? '没有符合筛选条件的手册参数。' : '手册给出什么就添加什么，没有的参数不占空行。';
    }
  }
  function innerMarkup() {
    const rows = visibleRows();
    return `<div class="mp-shell">
      <header class="mp-head"><div><h1 id="mp-title">电机档案</h1><p>只录手册已有的固有参数，保留名称、原值、单位与条件；切换档案仅用于查看参考。</p></div></header>
      <div class="mp-layout"><aside class="mp-list" aria-label="本机电机档案"><div class="mp-list-head"><span>本机档案</span><span>${library.length} 份</span></div>${library.map(p=>`<button type="button" data-mp-select="${esc(p.id)}" ${selected===p.id?'aria-current="true"':''}><strong>${esc(p.name)}</strong><small>${esc([p.manufacturer,p.model,p.revision].filter(Boolean).join(' · '))}</small><small>${p.fields.length} 项手册参数</small></button>`).join('')||'<p class="mp-empty">尚无档案</p>'}</aside>
      <section class="mp-editor"><div class="mp-tools"><button type="button" data-mp-action="new">新建档案</button><button type="button" data-mp-action="import">导入 JSON</button><button type="button" data-mp-action="export">导出 JSON</button><span class="mp-tools-spacer"></span><input type="search" class="mp-filter-input" data-mp-filter placeholder="筛选参数名 / 值 / 备注…" aria-label="筛选手册参数" value="${esc(filterText)}"><span id="mp-filter-count" class="mp-count">${filterText.trim() ? `显示 ${rows.length} / ${draft.fields.length} 项` : `共 ${draft.fields.length} 项`}</span><button type="button" class="mp-delete-btn" data-mp-action="delete" ${selected?'':'disabled'}>删除档案</button></div>
      <div class="mp-metadata">${metadata('name','档案名')}${metadata('manufacturer','厂家（可空）')}${metadata('model','型号（可空）')}${metadata('revision','手册版本（可空）')}${metadata('source_title','手册名称／来源（可空）')}${metadata('source_path','本机手册路径（可空）')}${metadata('notes','档案备注',true)}</div>
      <div class="mp-table-wrap"><table class="mp-table"><thead><tr><th>参数原名</th><th>原始值／范围／文本</th><th>原始单位</th><th>条件／原文备注</th><th>页码</th><th></th></tr></thead><tbody id="mp-tbody">${tableRowsHtml(rows)}</tbody></table><p id="mp-empty-hint" class="mp-empty" ${rows.length ? 'hidden' : ''}>${draft.fields.length ? '没有符合筛选条件的手册参数。' : '手册给出什么就添加什么，没有的参数不占空行。'}</p></div>
      <button type="button" class="mp-add" data-mp-action="add">＋ 添加手册参数</button></section></div>
      <footer class="mp-foot"><span id="mp-status"></span><button type="button" class="primary" data-mp-action="save">保存档案</button></footer>
    </div>`;
  }
  function render() {
    return `<div class="page mp-page" aria-label="电机档案">${innerMarkup()}</div>`;
  }
  function rerender() {
    const host = document.querySelector('.mp-page');
    if (!host) return;
    host.innerHTML = innerMarkup();
    status();
  }
  function abandon() { return !dirty || confirm('放弃尚未保存的档案草稿？'); }
  function discard() { draft=copy(library.find(p=>p.id===selected)||blank());dirty=false; }
  function confirmLeave() {
    if (!abandon()) return false;
    discard();
    return true;
  }

  document.addEventListener('input',e=> {
    if (!e.target.closest?.('.mp-page')) return;
    if (e.target.hasAttribute('data-mp-filter')) {
      filterText = e.target.value;
      patchFilteredRows();
      return;
    }
    if (e.target.dataset.mpMeta) draft[e.target.dataset.mpMeta]=e.target.value;
    else if (e.target.dataset.mpField) draft.fields[Number(e.target.dataset.mpRow)][e.target.dataset.mpField]=e.target.value;
    else return;
    dirty=true;status();
  });
  document.addEventListener('click',e=> {
    if (!e.target.closest?.('.mp-page')) return;
    const selectedButton=e.target.closest('[data-mp-select]');
    if(selectedButton) {if(!abandon())return;selected=selectedButton.dataset.mpSelect;draft=copy(library.find(p=>p.id===selected));dirty=false;filterText='';rerender();return;}
    const remove=e.target.closest('[data-mp-remove]');
    if(remove) {draft.fields.splice(Number(remove.dataset.mpRemove),1);dirty=true;rerender();return;}
    const action=e.target.closest('[data-mp-action]')?.dataset.mpAction;if(!action)return;
    if(action==='add') {draft.fields.push({name:'',value:'',unit:'',notes:'',page:''});dirty=true;filterText='';rerender();return;}
    if(action==='new') {if(!abandon())return;selected='';draft=blank();dirty=false;filterText='';message='新档案：各厂家字段可以不同。';rerender();return;}
    if(action==='save') {
      const error=model.validate(draft);if(error){dirty=false;message=error;status(true);dirty=true;return;}
      const saved=model.save(library,draft,crypto.randomUUID());library=saved.library;draft=saved.profile;selected=draft.id;dirty=false;message='已保存档案 · '+draft.fields.length+' 项，未生成缺失参数。';rerender();return;
    }
    if(action==='delete') {if(!selected||!confirm('删除本页档案“'+draft.name+'”？'))return;library=library.filter(p=>p.id!==selected);selected=library[0]?.id||'';draft=selected?copy(library[0]):blank();dirty=false;message='档案已删除。';rerender();return;}
    if(action==='export') {
      const error=model.validate(draft);if(error){message=error;dirty=false;status(true);dirty=true;return;}
      const data=JSON.stringify({schema_version:1,profile:draft},null,2);
      const a=document.createElement('a');a.href=URL.createObjectURL(new Blob([data],{type:'application/json'}));a.download='motor-profile.json';a.click();URL.revokeObjectURL(a.href);return;
    }
    if(action==='import') {
      if(!abandon())return;discard();const input=document.createElement('input');input.type='file';input.accept='.json,application/json';
      input.onchange=async()=>{try {const raw=JSON.parse(await input.files[0].text());if(raw.schema_version!==1)throw new Error('不支持的档案版本。');const profile=model.normalize(raw.profile);profile.id='';const error=model.validate(profile);if(error)throw new Error(error);const saved=model.save(library,profile,crypto.randomUUID());library=saved.library;draft=saved.profile;selected=draft.id;dirty=false;message='已作为新档案导入资料库。';rerender();}catch(error){message=error.message;dirty=false;status(true);}};input.click();
    }
  });
  window.MotorProfiles={render,confirmLeave,refreshStatus:status};
})();
