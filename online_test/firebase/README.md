# Firebase Setup for Typing Maestro Online Test Modes

Both **Anywhere Online Test Mode** (`/AnywhereTests/...`) and **Computer Lab Online Test Mode** (`/LabTests/{LAB_ID}/...`) work out of the box on Firebase's **Spark (free) plan** once Anonymous Authentication and the Realtime Database rules are enabled. Cloud Functions (`functions/index.js`) are also included if you deploy on the Blaze plan.

## 1. Enable Firebase Anonymous Authentication (Required for Secure Rules)
1. Open Firebase Console -> **Project: `typing-maestro-antigem`**.
2. Go to **Build -> Authentication -> Sign-in method**.
3. Click **Anonymous**, toggle **Enable**, and click **Save**.

## 2. Publish Realtime Database Security Rules
1. Go to **Build -> Realtime Database -> Rules**.
2. Paste the contents of [`database.rules.json`](./database.rules.json) and click **Publish**.
   - Guarantees:
     - Every user signs in anonymously without manual account creation.
     - Only the room's original creator (`ownerId === auth.uid`) can start the test, manage batches, kick candidates, or cancel the room.
     - Submitted student/candidate results (`results/{attemptId}`) are **write-once** (`!data.exists()`), so sequential students using the same lab PC can never overwrite prior students' results.
     - Score, WPM (`0..400`), and Accuracy (`0..100`) bounds are validated server-side.

## 3. Daily AR Typing Passage Automation (Free Account & Spark Plan — 05:00 AM IST)
The daily importer [`scripts/ar_typing_sync.py`](../../scripts/ar_typing_sync.py) runs at **05:00 AM IST** (`23:30 UTC`) via [`.github/workflows/ar_typing_daily.yml`](../../.github/workflows/ar_typing_daily.yml) on Firebase Spark (free) plan without requiring a paid AR Typing subscription:
- Strictly queries only the **4-day free-eligible window** (`today-7d`, `today-8d`, `today-9d`, `today-10d`) and skips the restricted last 6 days (`-0d..-6d`).
- Fetches up to **3 English + 3 Hindi (Mangal Inscript)** passages cleanly without failing if the account's daily free quota stops earlier, preserving existing Firebase passages on empty/limited runs.
1. Add these Repository Secrets under **GitHub -> Settings -> Secrets and variables -> Actions**:
   - `AR_TYPING_EMAIL`: AR Typing Platform account email.
   - `AR_TYPING_PASSWORD`: AR Typing Platform account password.
   - `FIREBASE_DB_URL`: `https://typing-maestro-antigem-default-rtdb.firebaseio.com`
   - `FIREBASE_SERVICE_ACCOUNT_JSON`: JSON key from Firebase Console -> **Project Settings -> Service accounts -> Generate new private key** (grants admin write privilege while `arTypingDaily` remains locked to `.write: false` for all clients).
   - `AR_ALERT_WEBHOOK_URL` *(optional)*: Webhook URL for failure/missing-passage alerts.

## 4. Optional: Deploy Cloud Functions (Blaze Plan)
```bash
cd online_test/firebase/functions
npm install
cd ..
firebase deploy --only database,functions
```
