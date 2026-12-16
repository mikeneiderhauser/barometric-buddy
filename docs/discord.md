# Discord

The device can post alerts to a Discord channel through a channel webhook. Handy for a family or
neighbourhood server where several people want to see pressure alerts. Discord gets alerts, reminders,
"cleared" messages and tests, but not the device's system messages (those are ntfy only).

## Set up

1. In Discord, open the channel's settings (gear icon) → **Integrations** → **Webhooks** →
   **New Webhook**. You need the *Manage Webhooks* permission on the server.
2. Give it a name and avatar if you like (the device overrides the name with its own device name),
   then **Copy Webhook URL**. It looks like `https://discord.com/api/webhooks/1234567890/AbCdEf...`.
3. On the device: **Connections → Discord**, turn it on, paste the URL, Save.
4. Press **Send test notification** at the top of the Connections tab.
5. In each rule that should post to Discord, tick **Discord** under destinations (Rules tab).

The webhook URL is a secret: anyone who has it can post to the channel. After saving, the field shows as
empty; leave it empty to keep the saved URL, or enter `-` to remove it. If the URL leaks, delete the
webhook in Discord and create a new one.

## What a message looks like

The device posts as its device name, with the title in bold and the message below it:

> **Office: Falling fast**
> Falling -1.42 mbar/hr (alert at -1.00 over 60 min).
> Now 1003.2 mbar.

Discord has no priorities, so a priority 5 rule looks the same as a priority 3 one. Use the channel's
notification settings (for example *All Messages* for that channel) to make sure people are notified, or
send the important rules to ntfy or Home Assistant as well.

## Notes

- Mentions (`@everyone`, roles) aren't added. Channel notification settings decide who gets pinged.
- Failed posts are retried 3 times; 4xx errors (deleted webhook, bad URL) aren't retried except 429
  (rate limited). The last result is shown under Connections → Notifications.
- The device doesn't verify Discord's certificate (same as for ntfy).
