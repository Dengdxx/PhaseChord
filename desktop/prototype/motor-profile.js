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
  let editing = false;
  let filterText = '';
  let message = '';

  fetch('../assets/motor_profiles/2804-a0.json').then(r=>r.json()).then(data=> {
    const p = model.normalize(data.profile);
    example = copy(p);
    if (!editing) {
      library = [p, copy(extraExample)];
      show(library.some(item => item.id === selected) ? selected : p.id);
    }
  }).catch(()=>{});

  function esc(value) { return String(value??'').replace(/[&<>"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'})[c]); }
  /** 手册里常查的几项，按参数原名挑出来放大；手册没给的不显示，也不换算。 */
  const KEY_FIELDS = [['极对数','槽极数'], ['相电阻','线电阻'], ['相电感'], ['额定电流','额定转矩'], ['最大电流','峰值转矩'], ['KV']];
  const keyField = names => names.map(name => draft.fields.find(f => f.name.includes(name))).find(Boolean);
  const COLUMNS = {name:'参数原名',value:'原始值',unit:'单位',notes:'条件与备注',page:'页码'};

  function status(error=false) {
    const el=document.getElementById('mp-status'); if (!el) return;
    el.textContent=dirty?'改动还没保存':message; el.toggleAttribute('data-error',error);
  }
  function metadata(key,label,wide=false) {
    return `<label class="${wide?'mp-wide':''}"><span>${label}</span><input data-mp-meta="${key}" value="${esc(draft[key])}"></label>`;
  }
  function visibleRows() {
    const q = filterText.trim().toLowerCase();
    return draft.fields
      .map((f, origIdx) => ({ f, origIdx }))
      .filter(({ f }) => !q || [f.name, f.value, f.unit, f.notes].some(s => (s || '').toLowerCase().includes(q)));
  }
  function tableRowsHtml(rows) {
    const keys = Object.keys(COLUMNS);
    if (!editing) return rows.map(({ f }) => `<tr><th scope="row">${esc(f.name)}</th>${keys.slice(1).map(k => `<td>${esc(f[k])}</td>`).join('')}</tr>`).join('');
    return rows.map(({ f, origIdx }) => `<tr>${keys.map(k=>`<td><textarea rows="1" aria-label="第${origIdx+1}行${COLUMNS[k]}" data-mp-row="${origIdx}" data-mp-field="${k}">${esc(f[k])}</textarea></td>`).join('')}<td><button type="button" aria-label="删除第${origIdx+1}行" data-mp-remove="${origIdx}">×</button></td></tr>`).join('');
  }
  const emptyText = () => draft.fields.length ? '没有符合筛选条件的参数。' : editing ? '手册给出什么就添加什么，没有的不用占空行。' : '这份档案还没有参数，点「编辑」添加。';
  const countText = rows => filterText.trim() ? `显示 ${rows.length} / ${draft.fields.length} 项` : `共 ${draft.fields.length} 项`;
  function patchFilteredRows() {
    const rows = visibleRows(), empty = document.getElementById('mp-empty-hint');
    document.getElementById('mp-tbody').innerHTML = tableRowsHtml(rows);
    document.getElementById('mp-filter-count').textContent = countText(rows);
    empty.hidden = rows.length > 0;
    empty.textContent = emptyText();
  }

  function listCard() {
    return `<section class="gh-card mp-list" aria-label="本机档案">
      <div class="mp-list-head"><h2>本机档案</h2><span>${library.length} 份</span></div>
      <div class="mp-items">${library.map(p=>`<button type="button" data-mp-select="${esc(p.id)}" ${selected===p.id?'aria-current="true"':''}><strong>${esc(p.name)}</strong><small>${esc([p.manufacturer,p.fields.length+' 项'].filter(Boolean).join(' · '))}</small></button>`).join('')||'<p class="mp-empty">还没有档案</p>'}</div>
      <button type="button" data-mp-action="new">新建档案</button><button type="button" data-mp-action="import">导入 JSON…</button>
    </section>`;
  }
  function headHtml() {
    if (editing) return `<div class="mp-head"><h1>${selected ? '编辑档案' : '新建档案'}</h1><span id="mp-status" role="status"></span><button type="button" data-mp-action="cancel">取消</button><button type="button" class="primary" data-mp-action="save">保存档案</button></div>
      <div class="mp-metadata">${metadata('name','档案名')}${metadata('manufacturer','厂家')}${metadata('model','型号')}${metadata('revision','手册版本')}${metadata('source_title','手册名称或来源')}${metadata('source_path','手册在本机的位置')}${metadata('notes','备注',true)}</div>`;
    const highlights = KEY_FIELDS.map(keyField).filter(Boolean);
    const source = [draft.manufacturer, draft.model, draft.revision, draft.source_title].filter(Boolean).join(' · ');
    return `<div class="mp-head"><div><h1>${esc(draft.name)}</h1><p>${esc(source)}</p>${draft.notes ? `<p>${esc(draft.notes)}</p>` : ''}</div>
        <span id="mp-status" role="status"></span><button type="button" data-mp-action="edit">编辑</button><button type="button" data-mp-action="export">导出 JSON…</button><button type="button" class="mp-delete" data-mp-action="delete">删除档案</button></div>
      ${highlights.length ? `<dl class="mp-key">${highlights.map(f => `<div><dt>${esc(f.name)}</dt><dd class="mono">${esc([f.value, f.unit].filter(Boolean).join(' '))}</dd></div>`).join('')}</dl>` : ''}`;
  }
  function innerMarkup() {
    if (!selected && !editing) return `${listCard()}<section class="gh-card mp-detail mp-none"><h1>还没有电机档案</h1><p>把手册里的参数存下来，调试时对照着看。</p><button type="button" class="primary gh-big" data-mp-action="new">新建档案</button></section>`;
    const rows = visibleRows();
    return `${listCard()}<section class="gh-card mp-detail" aria-label="档案内容">${headHtml()}
      <div class="mp-tools"><input type="search" data-mp-filter placeholder="筛选参数名、值或备注" aria-label="筛选参数" value="${esc(filterText)}"><span id="mp-filter-count" class="mono">${countText(rows)}</span><span>按手册原文保存，不会写进板卡，也不参与控制。</span>${editing ? '<button type="button" data-mp-action="add">添加参数</button>' : ''}</div>
      <div class="mp-table-wrap" tabindex="0" role="region" aria-label="手册参数表"><table class="mp-table" data-editing="${editing}"><thead><tr>${Object.values(COLUMNS).map(name => `<th scope="col">${name}</th>`).join('')}${editing ? '<th></th>' : ''}</tr></thead><tbody id="mp-tbody">${tableRowsHtml(rows)}</tbody></table><p id="mp-empty-hint" class="mp-empty" ${rows.length ? 'hidden' : ''}>${emptyText()}</p></div>
    </section>`;
  }
  function render() {
    return `<main class="page mp-page">${innerMarkup()}</main>`;
  }
  function rerender() {
    const host = document.querySelector('.mp-page');
    if (!host) return;
    host.innerHTML = innerMarkup();
    status();
  }
  /** 切到另一份档案或回到查看状态；丢弃的草稿由调用方先确认。 */
  function show(id, note='') {
    selected=id; draft=copy(library.find(p=>p.id===id)||blank()); dirty=false; editing=false; filterText=''; message=note;
    rerender();
  }
  function abandon() { return !dirty || confirm('放弃还没保存的改动？'); }
  function confirmLeave() {
    if (!abandon()) return false;
    show(library.some(p=>p.id===selected) ? selected : library[0]?.id || '');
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
    const picked=e.target.closest('[data-mp-select]');
    if(picked) {if(abandon())show(picked.dataset.mpSelect);return;}
    const remove=e.target.closest('[data-mp-remove]');
    if(remove) {draft.fields.splice(Number(remove.dataset.mpRemove),1);dirty=true;rerender();return;}
    const action=e.target.closest('[data-mp-action]')?.dataset.mpAction;if(!action)return;
    if(action==='add') {draft.fields.unshift({name:'',value:'',unit:'',notes:'',page:''});dirty=true;filterText='';rerender();document.querySelector('[data-mp-row="0"]').focus();return;}
    if(action==='edit') {editing=true;message='';rerender();return;}
    if(action==='cancel') {confirmLeave();return;}
    if(action==='new') {if(!abandon())return;show('');editing=true;rerender();document.querySelector('[data-mp-meta="name"]').focus();return;}
    if(action==='save') {
      const error=model.validate(draft);if(error){dirty=false;message=error;status(true);dirty=true;return;}
      const saved=model.save(library,draft,crypto.randomUUID());library=saved.library;show(saved.profile.id,'已保存');return;
    }
    if(action==='delete') {if(!confirm('删除本机档案“'+draft.name+'”？'))return;library=library.filter(p=>p.id!==selected);show(library[0]?.id||'','档案已删除');return;}
    if(action==='export') {
      const data=JSON.stringify({schema_version:1,profile:draft},null,2);
      const a=document.createElement('a');a.href=URL.createObjectURL(new Blob([data],{type:'application/json'}));a.download='motor-profile.json';a.click();URL.revokeObjectURL(a.href);return;
    }
    if(action==='import') {
      if(!abandon())return;const input=document.createElement('input');input.type='file';input.accept='.json,application/json';
      input.onchange=async()=>{try {const raw=JSON.parse(await input.files[0].text());if(raw.schema_version!==1)throw new Error('不支持的档案版本。');const profile=model.normalize(raw.profile);profile.id='';const error=model.validate(profile);if(error)throw new Error(error);const saved=model.save(library,profile,crypto.randomUUID());library=saved.library;show(saved.profile.id,'已导入为新档案');}catch(error){message=error.message;dirty=false;status(true);}};input.click();
    }
  });
  window.MotorProfiles={render,confirmLeave,refreshStatus:status};
})();
