import assert from "node:assert/strict";
import {test} from "node:test";
import {monitorState,observe} from "./connection-observation-reference.mjs";
import {ownerState,ownership,localFarm,beginAttempt,reconcile} from "./contract-reference.mjs";

const connect=(s=monitorState(),extra={})=>observe(s,{op:"connect",session:"child-A",now:1,confirmed:true,activeAttempt:true,...extra});
const poll=(s=connect(),extra={})=>observe(s,{op:"poll",now:2,timeoutMs:50,...extra});
const reply=(s=poll(),extra={})=>observe(s,{op:"reply",generation:s.generation,session:s.session,
  id:s.request?.id??1,version:1,now:s.lastNow+1,ok:true,snapshot:{state:"printing",progress:35},...extra});
const loss=(s,op="lost")=>observe(s,{op,generation:s.generation,session:s.session,now:s.lastNow+1});
const assertOffline=s=>{assert.equal(s.online,false);assert.equal(s.reading,null);assert.equal(s.request,null);assert.equal(s.session,null);};
test("fresh connection is offline until valid poll reply",()=>{
  assert.equal(connect().online,false);assert.equal(reply().reading.progress,35);
});
test("explicit handoff is required on all opens",()=>{
  assert.throws(()=>connect(monitorState(),{confirmed:false}),/explicit_handoff_required/);
  assert.throws(()=>connect(connect(),{now:2,session:"child-B"}),/explicit_handoff_required/);
});
test("second poll blocked while first outstanding",()=>assert.throws(()=>poll(poll(),{now:3}),/poll_unavailable/));
test("printer disconnect clears old status and holds active print for review",()=>{
  const s=loss(reply());assertOffline(s);assert.equal(s.reviewRequired,true);
  assert.throws(()=>poll(s,{now:s.lastNow+1}),/poll_unavailable/);
});
test("child exit during pending read clears request",()=>assertOffline(loss(poll())));
test("deadline equality is a timeout, not success",()=>{
  const s=poll();assertOffline(observe(s,{op:"tick",now:52}));
  assertOffline(reply(s,{now:52}));
});
test("tick before deadline does not fabricate a reply",()=>{
  const s=poll();assert.equal(observe(s,{op:"tick",now:51}).request.id,1);
});
test("wrong request ID closes active connection",()=>assertOffline(reply(poll(),{id:99})));
test("incompatible protocol closes active connection",()=>assertOffline(reply(poll(),{version:2})));
test("unsolicited duplicate reply clears current reading",()=>assertOffline(reply(reply())));
test("malformed input closes child and clears stale state",()=>assertOffline(loss(reply(),"malformed")));
test("nonfinite progress and invalid status are rejected",()=>{
  assertOffline(reply(poll(),{snapshot:{state:"printing",progress:NaN}}));
  assertOffline(reply(poll(),{snapshot:{state:"nonsense",progress:35}}));
});
test("negative response does not fall back or retry",()=>assertOffline(reply(poll(),{ok:false})));
test("identity/address change requires explicit new handoff",()=>assertOffline(loss(reply(),"identity_changed")));
test("retired child reply never mutates new session even with reused request ID",()=>{
  const old=poll(), down=loss(old), fresh=poll(connect(down,{session:"child-B",now:4}),{now:5});
  const stale=observe(fresh,{op:"reply",generation:old.generation,session:old.session,id:1,version:1,now:6,ok:true,
    snapshot:{state:"finished",progress:100}});
  assert.strictEqual(stale,fresh);assert.equal(reply(fresh).reading.state,"printing");
});
test("late reply after timeout remains ignored",()=>{
  const old=poll(),down=observe(old,{op:"tick",now:53});
  assert.strictEqual(observe(down,{op:"reply",generation:old.generation,session:old.session,id:1,version:1,now:54,ok:true}),down);
});
test("idle or finished after reconnect must not clear uncertainty",()=>{
  const down=loss(reply());
  const fresh=poll(connect(down,{now:5,session:"child-B",activeAttempt:false}),{now:6});
  for(const state of ["idle","finished"])assert.equal(reply(fresh,{snapshot:{state,progress:100}}).reviewRequired,true);
});
test("deadline and monotonic-time validation rejects invalid input",()=>{
  assert.throws(()=>poll(connect(),{timeoutMs:0}),/invalid_deadline/);
  assert.throws(()=>poll(connect(),{now:0}),/invalid_clock/);
});

const physicalId="printer-A", claim={physicalId,op:"claim",session:"controller-A",
  identityVerified:true,osLockHeld:true,handoffConfirmed:true};
const hold=()=>ownership(ownerState(physicalId),claim);
const event=(s,op,extra={})=>({physicalId,session:s.owner,generation:s.generation,op,...extra});
test("second controlling app cannot take an active claim",()=>{
  const s=hold();assert.throws(()=>ownership(s,{...claim,session:"controller-B"}),/claim_blocked/);
});
test("lost transfer acknowledgement retains unresolved operation, no start or re-claim",()=>{
  let s=hold();s=ownership(s,event(s,"record_pending",{operationId:"transfer-1"}));
  assert.throws(()=>ownership(s,event(s,"record_pending",{operationId:"start-1"})),/pending_operation/);
  s=ownership(s,event(s,"lost"));assert.equal(s.pending,"transfer-1");assert.equal(s.recovery,true);
  assert.throws(()=>ownership(s,{...claim,session:"controller-B"}),/claim_blocked/);
});
test("crash recovery must reference same operation and explicit physical review",()=>{
  let s=hold();s=ownership(s,event(s,"record_pending",{operationId:"start-1"}));s=ownership(s,event(s,"lost"));
  assert.throws(()=>ownership(s,{...claim,op:"recover",reviewedPhysicalState:false,resolvedOperationId:"start-1"}),/recovery_blocked/);
  assert.throws(()=>ownership(s,{...claim,op:"recover",reviewedPhysicalState:true,resolvedOperationId:"transfer-1"}),/unresolved_operation/);
});
test("correct explicit resolution permits fresh generation; stale callbacks fenced",()=>{
  let s=hold();const old=s;s=ownership(s,event(s,"record_pending",{operationId:"start-1"}));s=ownership(s,event(s,"lost"));
  s=ownership(s,{...claim,op:"recover",reviewedPhysicalState:true,resolvedOperationId:"start-1"});
  s=ownership(s,{...claim,session:"controller-B"});assert.equal(s.generation,old.generation+1);
  assert.throws(()=>ownership(s,event(old,"record_pending",{operationId:"stale"})),/stale_owner/);
});
test("normal handoff blocks undrained or active unresolved print",()=>{
  const s=hold();assert.throws(()=>ownership(s,event(s,"release",{drained:false,activePrintResolved:true})),/unsafe_release/);
  assert.throws(()=>ownership(s,event(s,"release",{drained:true,activePrintResolved:false})),/unsafe_release/);
});
test("unknown physical alias cannot claim same state",()=>{
  assert.throws(()=>ownership(hold(),{...claim,physicalId:"printer-B"}),/identity_mismatch/);
});
test("observation and reconnect cannot auto-reconcile; explicit completion replay is no-op",()=>{
  let stock=localFarm([{id:"black",remainingMg:100000},{id:"white",remainingMg:10000},{id:"red",remainingMg:10000}]);
  const bindings=[{tool:0,spoolId:"black",estimatedMg:2440},{tool:1,spoolId:"white",estimatedMg:300},{tool:2,spoolId:"red",estimatedMg:140}];
  stock=beginAttempt(stock,{id:"a1",plateId:"p1",sliceHash:"a".repeat(64),bindings,operatorConfirmed:true,authority:"local"});
  const before=JSON.parse(JSON.stringify(stock)),s=loss(reply());assert.equal(s.reviewRequired,true);
  const fresh=poll(connect(s,{now:5,session:"child-B",activeAttempt:true}),{now:6});
  assert.equal(reply(fresh,{snapshot:{state:"finished",progress:100}}).reading.state,"finished");
  assert.deepEqual(stock,before);
  const completion={attemptId:"a1",outcome:"finished",usage:bindings.map(b=>({tool:b.tool,mg:b.estimatedMg,basis:"estimate"})),operatorConfirmed:true,authority:"local"};
  assert.throws(()=>reconcile(stock,{...completion,operatorConfirmed:false}),/invalid_reconciliation/);
  assert.throws(()=>reconcile(stock,{...completion,authority:"hosted"}),/wrong_authority/);
  stock=reconcile(stock,completion);assert.deepEqual(stock.spools.map(s=>s.remainingMg),[97560,9700,9860]);
  assert.deepEqual(reconcile(stock,completion),stock);
});
