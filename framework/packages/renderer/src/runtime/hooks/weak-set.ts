export class WeakObjectSet<T extends object> implements Iterable<T> {
    private readonly refs = new Set<WeakRef<T>>();
    private readonly byObject = new WeakMap<T, WeakRef<T>>();
    private readonly finalizer: FinalizationRegistry<WeakRef<T>> | null;

    constructor() {
        this.finalizer = typeof FinalizationRegistry === "function"
            ? new FinalizationRegistry<WeakRef<T>>(ref => {
                    this.refs.delete(ref);
                })
            : null;
    }

    has(obj: T): boolean {
        return this.byObject.has(obj);
    }

    add(obj: T): boolean {
        if (this.byObject.has(obj)) {
            return false;
        }
        const ref = new WeakRef(obj);
        this.byObject.set(obj, ref);
        this.refs.add(ref);
        this.finalizer?.register(obj, ref, ref);
        return true;
    }

    delete(obj: T): boolean {
        const ref = this.byObject.get(obj);
        if (!ref) {
            return false;
        }
        this.byObject.delete(obj);
        this.refs.delete(ref);
        this.finalizer?.unregister(ref);
        return true;
    }

    * [Symbol.iterator](): IterableIterator<T> {
        for (const ref of this.refs) {
            const obj = ref.deref();
            if (obj === undefined) {
                this.refs.delete(ref);
                continue;
            }
            yield obj;
        }
    }

    snapshot(): T[] {
        const out: T[] = [];
        for (const ref of this.refs) {
            const obj = ref.deref();
            if (obj === undefined) {
                this.refs.delete(ref);
                continue;
            }
            out.push(obj);
        }
        return out;
    }
}
