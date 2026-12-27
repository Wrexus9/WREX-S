// Dormant E4 compatibility registry. Evidence is descriptive; never a printer grant.
// A physical binding is established by the real adapter/operator outside this model.
const profiles = {
  moonraker:{model:"K1 Max",features:["status","transfer","start","pause","resume","cancel"]},
  flashforge:{model:"Creator 5 Pro",features:["status","transfer","start","pause","resume","cancel","camera","multitool","reconcile"]}
};
const features=["status","transfer","start","pause","resume","cancel","camera","multitool","reconcile"];
const slotScoped=new Set(["transfer","start","multitool","reconcile"]);
const require=(condition,code)=>{if(!condition)throw Error(code);};
const token=v=>typeof v==="string"&&/^[A-Za-z0-9_-]{1,80}$/.test(v);
const clock=v=>Number.isSafeInteger(v)&&v>=0;
const version=v=>typeof v==="string"&&v.length>0&&v.length<=160&&v===v.trim()&&
  !/[\u0000-\u001f\u007f]/.test(v)&&!["unknown","n/a","none","?","-"].includes(v.toLowerCase()) ? v : null;
const candidate=(p,f)=>profiles[p.provider].features.includes(f);
const get=(r,id)=>{const p=r.printers.find(p=>p.id===id);require(p,"unknown_binding");return p;};
const replace=(r,p)=>({...r,printers:r.printers.map(old=>old.id===p.id?p:old)});
const bump=(p,list)=>Object.fromEntries(features.map(f=>[f,p.epochs[f]+(list.includes(f)?1:0)]));
const scope=(p,f)=>({physicalId:p.id,provider:p.provider,model:p.model,firmware:p.firmware,
  adapter:p.adapter,slotMap:slotScoped.has(f)?p.slotMap:null,epoch:p.epochs[f],feature:f});
const sameScope=(a,b)=>a&&b&&Object.keys(b).every(k=>a[k]===b[k])&&Object.keys(a).length===Object.keys(b).length;
const fresh=(p,now,maxAge)=>clock(now)&&clock(maxAge)&&maxAge>0&&p.session!==null&&
  p.observedAt!==null&&now>=p.observedAt&&now-p.observedAt<=maxAge;
const known=(p,f)=>p.firmware!==null&&p.adapter!==null&&(!slotScoped.has(f)||p.slotMap!==null);

export const registry=()=>({printers:[]});

export function registerBinding(r,{physicalId,provider,model,identityConfirmed}) {
  require(token(physicalId)&&Object.hasOwn(profiles,provider)&&profiles[provider].model===model&&
    identityConfirmed===true&&!r.printers.some(p=>p.id===physicalId),"binding_review_required");
  return {...r,printers:[...r.printers,{id:physicalId,provider,model,firmware:null,adapter:null,
    slotMap:null,epochs:Object.fromEntries(features.map(f=>[f,0])),session:null,generation:0,
    observedAt:null,lastNow:0,evidence:[]}]};
}

export function openObservation(r,physicalId,{session,confirmed,now}) {
  const p=get(r,physicalId);
  require(token(session)&&confirmed===true&&p.session===null&&clock(now)&&now>=p.lastNow,
    "handoff_required");
  require(p.generation<Number.MAX_SAFE_INTEGER,"generation_exhausted");
  return replace(r,{...p,session,generation:p.generation+1,observedAt:null,lastNow:now});
}

export function disconnect(r,physicalId,{session,generation,now}) {
  const p=get(r,physicalId);
  if(p.session!==session||p.generation!==generation||p.session===null)return r;
  require(clock(now)&&now>=p.lastNow,"invalid_clock");
  // Current eligibility is gone; session and physical state require a fresh handoff.
  return replace(r,{...p,session:null,observedAt:null,lastNow:now});
}

export function recordObservation(r,physicalId,event) {
  const p=get(r,physicalId);
  if(p.session!==event.session||p.generation!==event.generation||p.session===null)return r;
  require(clock(event.now)&&event.now>=p.lastNow,"invalid_clock");
  if(event.provider!==p.provider||event.model!==p.model||event.bindingMatched!==true) {
    // An ambiguous physical target invalidates all evidence. No provider fallback.
    return replace(r,{...p,firmware:null,adapter:null,slotMap:null,session:null,
      observedAt:null,lastNow:event.now,epochs:bump(p,features)});
  }
  const firmware=version(event.firmware),adapter=version(event.adapter),slotMap=version(event.slotMap);
  const changed=firmware!==p.firmware||adapter!==p.adapter ? features :
    slotMap!==p.slotMap ? [...slotScoped] : [];
  return replace(r,{...p,firmware,adapter,slotMap,observedAt:event.now,lastNow:event.now,epochs:bump(p,changed)});
}

export function report(r,physicalId,{now,maxAgeMs}) {
  require(clock(now)&&clock(maxAgeMs)&&maxAgeMs>0,"invalid_freshness_policy");
  const p=get(r,physicalId), reachable=fresh(p,now,maxAgeMs);
  return {physicalId,firmware:p.firmware,adapter:p.adapter,slotMap:p.slotMap,reachable,
    features:Object.fromEntries(features.map(feature=>{
      const target=scope(p,feature);
      const evidence=p.evidence.findLast(e=>sameScope(e.scope,target));
      const supported=candidate(p,feature), sufficient=known(p,feature);
      const verified=supported&&sufficient&&evidence?.passed===true;
      return [feature,{candidate:supported,scope:target,
        evidence:!supported?"unverified":!sufficient?"unknown_context":verified?"verified":
          evidence?.passed===false?"failed":"candidate",
        evidenceId:evidence?.id??null,
        // No writes, even if prior supervised verification exists.
        pilotAvailable:feature==="status"&&verified&&reachable}];
    }))};
}

export function verifyFeature(r,physicalId,event) {
  const p=get(r,physicalId),feature=event.feature;
  require(features.includes(feature)&&candidate(p,feature)&&known(p,feature)&&
    event.operatorReviewed===true&&typeof event.passed==="boolean"&&token(event.evidenceId)&&
    !r.printers.some(x=>x.evidence.some(e=>e.id===event.evidenceId))&&
    fresh(p,event.now,event.maxAgeMs)&&event.session===p.session&&event.generation===p.generation&&
    sameScope(event.scope,scope(p,feature)), "verification_review_required");
  return replace(r,{...p,evidence:[...p.evidence,{id:event.evidenceId,scope:scope(p,feature),
    passed:event.passed,reviewedAt:event.now}]});
}
