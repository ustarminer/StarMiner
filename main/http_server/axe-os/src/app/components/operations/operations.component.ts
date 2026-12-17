import { Component, OnDestroy, OnInit, inject } from '@angular/core';
import { HttpClient } from '@angular/common/http';
import { DatePipe, DecimalPipe } from '@angular/common';
import { FormsModule } from '@angular/forms';
import { firstValueFrom, timeout } from 'rxjs';
import { SystemInfo } from '../../generated/models';
import { getHttpErrorMessage } from '../../utils/error-handler';

type Config = Record<string, number>;
interface Point { mhz:number; mv:number }
interface Ops {
  settings:Config; signedUpdates:boolean; clockReady:boolean; storageError:boolean;
  quietActive:boolean; saved:Point[]; confirmation:number;
  journal:(Point & {event:string;second:number;jth:number})[];
}
interface HistoryData {
  points:number[][]; events:{event_type:string;timestamp:number;difficulty?:number}[];
  kwh:number; seconds:number; device:string;
}
const range:Record<string,number[]> = {
  quiet:[0,1],schedule:[0,1],start:[0,1439],end:[0,1439],sleep:[0,1],page:[0,3],
  watchdog:[0,1],cap:[18,27],efficient:[0,1]
};

@Component({
  selector:'app-operations', standalone:true, imports:[DatePipe,DecimalPipe,FormsModule],
  templateUrl:'./operations.component.html',styleUrls:['./operations.component.scss']
})
export class OperationsComponent implements OnInit, OnDestroy {
  private http=inject(HttpClient);
  private timer?: ReturnType<typeof setInterval>;
  private reading=false;
  fr=(localStorage.getItem('axe-language') || navigator.language).startsWith('fr');
  t(en:string,fr:string){return this.fr?fr:en;}
  ops?:Ops;
  info?:SystemInfo;
  cfg:Config={};
  dirty=false;
  busy=false;
  error='';
  notice='';
  bridge=localStorage.getItem('axe-history') || '';
  price=Number(localStorage.getItem('axe-price') || '0.20');
  days=1;
  metric=1;
  history?:HistoryData;
  historyError='';
  profiles=['Eco','Balanced','Performance'];
  units=['','GH/s','W','°C','°C'];
  flags=[
    ['quiet','Quiet mode','Mode silencieux'],
    ['schedule','Quiet hours (UTC)','Plage silencieuse (UTC)'],
    ['sleep','Sleep display during quiet hours','Éteindre l’écran en mode silencieux'],
    ['efficient','Prefer best measured J/TH','Privilégier le meilleur rendement mesuré'],
    ['watchdog','Pause after 120 s without hashing','Pause après 120 s sans calcul'],
    ['lock','Require BOOT confirmation for pool changes','Confirmer les changements de pool avec BOOT']
  ];
  ngOnInit(){this.refresh();this.timer=setInterval(()=>this.refresh(),5000);if(this.bridge)this.loadHistory();}
  ngOnDestroy(){clearInterval(this.timer);}
  language(){localStorage.setItem('axe-language',this.fr?'en':'fr');location.reload();}
  async refresh(){
    if(this.reading)return;
    this.reading=true;
    try{
      const [ops,info]=await Promise.all([
        firstValueFrom(this.http.get<Ops>('/api/system/controls').pipe(timeout(7000))),
        firstValueFrom(this.http.get<SystemInfo>('/api/system/info').pipe(timeout(7000)))]);
      this.ops=ops;this.info=info;
      if(!this.dirty)this.cfg={...ops.settings};
      this.error='';
    }catch{this.error=this.t('Device unavailable','Appareil indisponible');}
    finally{this.reading=false;}
  }
  async apply(body:Config){
    if(this.busy)return;
    this.busy=true;
    this.notice='';
    try{
      await firstValueFrom(this.http.post('/api/system/controls',body).pipe(timeout(8000)));
      if(!body['recall'])this.dirty=false;
      this.notice=this.t('Request accepted','Demande acceptée');
      await this.refresh();
    }catch(e){this.notice=getHttpErrorMessage(e);}
    finally{this.busy=false;}
  }
  time(key:string){const m=this.cfg[key];return [Math.floor(m/60),m%60].map(n=>String(n).padStart(2,'0')).join(':');}
  changeTime(key:string,v:string){
    if(!v)return;
    const [h,m]=v.split(':').map(Number);this.cfg[key]=h*60+m;this.dirty=true;
  }
  storePrice(){
    if(!Number.isFinite(this.price)||this.price<0)this.price=0;
    localStorage.setItem('axe-price',String(this.price));
  }
  get odds(){
    const d=Number(this.info?.networkDifficulty),h=Number(this.info?.hashRate_1h);
    return d>0 && h>0 ? -100*Math.expm1(-h*1e9*365*86400/(d*2**32)):null;
  }
  backup(){
    if(!this.ops)return;
    const settings=Object.fromEntries(Object.keys(range).map(k=>[k,this.ops!.settings[k]]));
    const blob=new Blob([JSON.stringify({format:'starminer-ops-v1',settings},null,2)],{type:'application/json'});
    const a=document.createElement('a');a.download='starminer-settings.json';a.href=URL.createObjectURL(blob);
    a.click();setTimeout(()=>URL.revokeObjectURL(a.href),1000);
  }
  async restore(input:HTMLInputElement){
    const file=input.files?.[0];input.value='';if(!file)return;
    try{
      if(file.size>4096)throw Error();
      const raw=JSON.parse(await file.text());
      if(raw.format!=='starminer-ops-v1')throw Error();
      const next={...this.cfg};
      for(const [key,[min,max]] of Object.entries(range)){
        const n=raw.settings[key];if(!Number.isInteger(n)||n<min||n>max)throw Error();
        next[key]=n;
      }
      this.cfg=next;this.dirty=true;this.notice=this.t('Review then save','Vérifie les valeurs puis enregistre');
    }catch{this.notice=this.t('Invalid backup','Sauvegarde invalide');}
  }
  async loadHistory(){
    this.historyError='';this.history=undefined;
    if(!this.bridge){localStorage.removeItem('axe-history');return;}
    try{
      const url=new URL(this.bridge);
      if(!['http:','https:'].includes(url.protocol)||url.username||url.password)throw Error();
      const days=this.days;
      const data=await firstValueFrom(this.http.get<HistoryData>(url.origin+'/history/'+days).pipe(timeout(8000)));
      if(!Array.isArray(data.points)||!Array.isArray(data.events)||data.points.length>1000)throw Error();
      if(days===this.days){this.history=data;localStorage.setItem('axe-history',url.origin);}
    }catch{this.historyError=this.t('Check the bridge URL and permitted origin','Vérifie l’adresse du service et l’origine autorisée');}
  }
  get plot(){
    const rows=this.history?.points||[];
    const values=rows.map(r=>r[this.metric]);
    const low=Math.min(...values), high=Math.max(...values);
    const start=rows[0]?.[0], span=(rows[rows.length-1]?.[0]-start)||1;
    const line=rows.map((r,i)=>{
      const gap=!i || (r[0]-rows[i-1][0])>({1:600,7:3600,30:14400}[this.days]||600);
      return (gap?'M':'L')+((r[0]-start)*700/span)+','+(148-(r[this.metric]-low)*144/(high-low||1));
    }).join(' ');
    return {low,high,line,start,end:start+span};
  }
}
