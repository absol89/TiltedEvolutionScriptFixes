import { Inject, Injectable, NgZone, OnDestroy } from '@angular/core';
import { BehaviorSubject } from 'rxjs';
import { TRADE_INVITE_POLICY, TradeInvitePolicy } from './trade-invite-policy';

export interface TradeItem {
  baseId: string;
  count: number;
  name: string;
  category: string;
}

export interface LocalSpellItem {
  hex: string;
  name: string;
  difficulty: number;
  school: string;
}

export interface InteractionWheelState {
  visible: boolean;
  targetPlayerId: number;
  targetName: string;
}

export interface TradeState {
  state: number; // 0 closed, 1 incoming, 2 outgoing, 3 active, 4 completed, 5 error
  partnerPlayerId: number;
  partnerName: string;
  statusMessage: string;
  myGold: number;
  partnerGold: number;
  myReady: boolean;
  partnerReady: boolean;
  myConfirmed: boolean;
  partnerConfirmed: boolean;
  myItems: TradeItem[];
  partnerItems: TradeItem[];
}

export interface SpellTeachState {
  active: boolean;
  pendingOffer: boolean;
  action: number; // 0 start, 1 cancelled, 2 completed, 3 error, 4 pending offer
  teacherPlayerId: number;
  teacherName: string;
  spellFormIdHex: string;
  spellName: string;
  difficulty: number; // 1..3
}

export function decodeTradeItems(encoded: string): TradeItem[] {
  if (!encoded) return [];
  return encoded
    .split(';')
    .filter(Boolean)
    .map(chunk => {
      const [baseId, countStr, name, category] = chunk.split('|');
      return {
        baseId: (baseId || '').toUpperCase(),
        count: parseInt(countStr || '1', 10) || 1,
        name: name || `Item ${baseId}`,
        category: category || 'Misc',
      };
    })
    .filter(item => item.baseId.length > 0 && item.count > 0);
}

export function encodeTradeItems(items: TradeItem[]): string {
  return items
    .filter(i => i.baseId && i.count > 0)
    .map(
      i =>
        `${i.baseId}|${i.count}|${i.name.replace(/[|;]/g, ' ')}|${i.category.replace(/[|;]/g, ' ')}`,
    )
    .join(';');
}

const EMPTY_TRADE: TradeState = {
  state: 0,
  partnerPlayerId: 0,
  partnerName: '',
  statusMessage: '',
  myGold: 0,
  partnerGold: 0,
  myReady: false,
  partnerReady: false,
  myConfirmed: false,
  partnerConfirmed: false,
  myItems: [],
  partnerItems: [],
};

@Injectable({ providedIn: 'root' })
export class InteractionService implements OnDestroy {
  public readonly localSpells$ = new BehaviorSubject<LocalSpellItem[]>([]);
  public readonly wheel$ = new BehaviorSubject<InteractionWheelState>({
    visible: false,
    targetPlayerId: 0,
    targetName: '',
  });

  public readonly trade$ = new BehaviorSubject<TradeState>({ ...EMPTY_TRADE });
  public readonly inventory$ = new BehaviorSubject<TradeItem[]>([]);
  public readonly spellTeach$ = new BehaviorSubject<SpellTeachState>({
    active: false,
    pendingOffer: false,
    action: 1,
    teacherPlayerId: 0,
    teacherName: '',
    spellFormIdHex: '',
    spellName: '',
    difficulty: 1,
  });

  private readonly disconnect = () => this.zone.run(() => {
    this.wheel$.next({ visible: false, targetPlayerId: 0, targetName: '' });
    this.trade$.next({ ...EMPTY_TRADE });
    this.inventory$.next([]);
    this.localSpells$.next([]);
    this.spellTeach$.next({ ...this.spellTeach$.value, active: false, pendingOffer: false, action: 1 });
  });

  public constructor(
    private readonly zone: NgZone,
    @Inject(TRADE_INVITE_POLICY) private readonly policy: TradeInvitePolicy,
  ) {
    skyrimtogether.on('disconnect', this.disconnect);
    skyrimtogether.on(
      'openInteractionWheel',
      this.onOpenWheel.bind(this),
    );
    skyrimtogether.on('setTradeInventory', this.onSetInventory.bind(this));
    skyrimtogether.on('setLocalSpells', this.onSetLocalSpells.bind(this));
    skyrimtogether.on('tradeState', this.onTradeState.bind(this));
    skyrimtogether.on('spellTeachState', this.onSpellTeachState.bind(this));
  }

  public ngOnDestroy(): void {
    skyrimtogether.off('disconnect', this.disconnect);
    skyrimtogether.off('openInteractionWheel');
    skyrimtogether.off('setTradeInventory');
    skyrimtogether.off('setLocalSpells');
    skyrimtogether.off('tradeState');
    skyrimtogether.off('spellTeachState');
  }

  private onSetLocalSpells(encoded: string): void {
    this.zone.run(() => {
      const items: LocalSpellItem[] = (encoded || '')
        .split(';')
        .filter(Boolean)
        .map(chunk => {
          const [hex, name, diffStr, school] = chunk.split('|');
          return {
            hex: (hex || '').toUpperCase(),
            name: name || `Spell ${hex}`,
            difficulty: Math.min(3, Math.max(1, parseInt(diffStr || '1', 10) || 1)),
            school: school || 'Other',
          };
        })
        .filter(s => s.hex.length > 0);
      this.localSpells$.next(items);
    });
  }

  private onOpenWheel(targetPlayerId: number, targetName: string): void {
    this.zone.run(() => {
      this.wheel$.next({
        visible: true,
        targetPlayerId,
        targetName: this.policy.displayName(targetPlayerId, targetName),
      });
    });
  }

  private onSetInventory(encoded: string): void {
    this.zone.run(() => {
      this.inventory$.next(decodeTradeItems(encoded));
    });
  }

  private onTradeState(
    state: number,
    partnerPlayerId: number,
    partnerName: string,
    statusMessage: string,
    myGold: number,
    partnerGold: number,
    myReady: number,
    partnerReady: number,
    myConfirmed: number,
    partnerConfirmed: number,
    myItemsEncoded: string,
    partnerItemsEncoded: string,
  ): void {
    this.zone.run(() => {
      if (state === 1 && !this.policy.acceptsTradeInvite(partnerPlayerId)) {
        skyrimtogether.tradeAction(2, partnerPlayerId, 0, 0, '');
        return;
      }
      if (state === 3 && this.trade$.value.state !== 3) {
        skyrimtogether.requestLocalInventory();
      }
      this.trade$.next({
        state,
        partnerPlayerId,
        partnerName: this.policy.displayName(partnerPlayerId, partnerName),
        statusMessage,
        myGold,
        partnerGold,
        myReady: !!myReady,
        partnerReady: !!partnerReady,
        myConfirmed: !!myConfirmed,
        partnerConfirmed: !!partnerConfirmed,
        myItems: decodeTradeItems(myItemsEncoded),
        partnerItems: decodeTradeItems(partnerItemsEncoded),
      });
      if (state === 0 || state === 4 || state === 5) {
        setTimeout(() => {
          if (this.trade$.value.state === state) {
            this.trade$.next({ ...EMPTY_TRADE });
          }
        }, 1800);
      }
    });
  }

  private onSpellTeachState(
    action: number,
    teacherPlayerId: number,
    teacherName: string,
    spellFormIdHex: string,
    spellName: string,
    difficulty: number,
  ): void {
    this.zone.run(() => {
      this.spellTeach$.next({
        active: action === 0,
        pendingOffer: action === 4,
        action,
        teacherPlayerId,
        teacherName: this.policy.displayName(teacherPlayerId, teacherName),
        spellFormIdHex,
        spellName,
        difficulty: difficulty || 1,
      });
    });
  }

  public closeWheel(): void {
    this.wheel$.next({ visible: false, targetPlayerId: 0, targetName: '' });
    skyrimtogether.closeInteractionWheel();
  }

  public requestTrade(targetPlayerId: number): void {
    this.wheel$.next({ visible: false, targetPlayerId: 0, targetName: '' });
    skyrimtogether.tradeAction(0, targetPlayerId, 0, 0, '');
  }

  public acceptTradeInvite(): void {
    skyrimtogether.tradeAction(1, this.trade$.value.partnerPlayerId, 0, 0, '');
  }

  public declineTradeInvite(): void {
    skyrimtogether.tradeAction(2, this.trade$.value.partnerPlayerId, 0, 0, '');
    this.trade$.next({ ...EMPTY_TRADE });
  }

  public updateOffer(items: TradeItem[], gold: number): void {
    skyrimtogether.tradeAction(
      3,
      this.trade$.value.partnerPlayerId,
      Math.max(0, Math.floor(gold || 0)),
      0,
      encodeTradeItems(items),
    );
  }

  public setReady(ready: boolean): void {
    skyrimtogether.tradeAction(
      4,
      this.trade$.value.partnerPlayerId,
      0,
      ready ? 1 : 0,
      '',
    );
  }

  public confirmTrade(): void {
    skyrimtogether.tradeAction(5, this.trade$.value.partnerPlayerId, 0, 1, '');
  }

  public cancelTrade(): void {
    skyrimtogether.tradeAction(6, this.trade$.value.partnerPlayerId, 0, 0, '');
    this.trade$.next({ ...EMPTY_TRADE });
  }

  public offerSpell(
    targetPlayerId: number,
    spellFormIdHex: string,
    spellName: string,
    difficulty: number,
  ): void {
    this.wheel$.next({ visible: false, targetPlayerId: 0, targetName: '' });
    skyrimtogether.closeInteractionWheel();
    skyrimtogether.spellTeachAction(
      0,
      targetPlayerId,
      spellFormIdHex,
      spellName,
      difficulty,
    );
  }

  public acceptSpellOffer(): void {
    const s = this.spellTeach$.value;
    skyrimtogether.spellTeachAction(
      3,
      s.teacherPlayerId,
      s.spellFormIdHex,
      s.spellName,
      s.difficulty,
    );
    this.spellTeach$.next({ ...s, pendingOffer: false });
  }

  public declineSpellOffer(): void {
    const s = this.spellTeach$.value;
    skyrimtogether.spellTeachAction(
      2,
      s.teacherPlayerId,
      s.spellFormIdHex,
      s.spellName,
      s.difficulty,
    );
    this.spellTeach$.next({ ...s, active: false, pendingOffer: false, action: 1 });
    skyrimtogether.closeInteractionWheel();
  }

  public completeSpellMinigame(): void {
    const s = this.spellTeach$.value;
    skyrimtogether.spellTeachAction(
      1,
      s.teacherPlayerId,
      s.spellFormIdHex,
      s.spellName,
      s.difficulty,
    );
    this.spellTeach$.next({ ...s, active: false, pendingOffer: false, action: 2 });
    setTimeout(() => skyrimtogether.closeInteractionWheel(), 1500);
  }

  public cancelSpellMinigame(): void {
    const s = this.spellTeach$.value;
    skyrimtogether.spellTeachAction(
      2,
      s.teacherPlayerId,
      s.spellFormIdHex,
      s.spellName,
      s.difficulty,
    );
    this.spellTeach$.next({ ...s, active: false, pendingOffer: false, action: 1 });
    skyrimtogether.closeInteractionWheel();
  }
}
