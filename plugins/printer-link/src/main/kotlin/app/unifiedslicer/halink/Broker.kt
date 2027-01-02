package app.unifiedslicer.halink

import org.eclipse.paho.client.mqttv3.IMqttDeliveryToken
import org.eclipse.paho.client.mqttv3.MqttAsyncClient
import org.eclipse.paho.client.mqttv3.MqttCallbackExtended
import org.eclipse.paho.client.mqttv3.MqttConnectOptions
import org.eclipse.paho.client.mqttv3.MqttException
import org.eclipse.paho.client.mqttv3.MqttMessage
import org.eclipse.paho.client.mqttv3.persist.MemoryPersistence
import java.util.concurrent.ConcurrentHashMap

/**
 * The connection to Home Assistant's MQTT broker. Retained messages are sent again only when they
 * change or the broker was away. Unlike core's MqttLink it needs a last will, so Home Assistant
 * shows the printers as unavailable when this service dies.
 */
class Broker(url: String, private val user: String, private val password: String, private val onCommand: (topic: String, text: String) -> Unit) {
    private val client = MqttAsyncClient(url, "unified-printer-link", MemoryPersistence())
    private val sent = ConcurrentHashMap<String, String>()

    init {
        client.setCallback(object : MqttCallbackExtended {
            override fun connectComplete(reconnect: Boolean, uri: String?) {
                sent.clear() // the broker may have lost its retained messages
                client.subscribe(arrayOf(HomeAssistant.COMMAND, HomeAssistant.commandTopic("+")), intArrayOf(1, 1))
                client.publish(HomeAssistant.STATUS, "online".toByteArray(), 1, true)
            }
            override fun connectionLost(cause: Throwable?) = log("Lost the MQTT broker: ${cause?.message}")
            override fun deliveryComplete(token: IMqttDeliveryToken?) {}
            override fun messageArrived(topic: String, m: MqttMessage) {
                // A retained command is an old one: never act on it.
                if (!m.isRetained) runCatching { onCommand(topic, String(m.payload, Charsets.UTF_8)) }
            }
        })
    }

    /** True when connected, after trying once if this is the first connection. */
    fun ready(): Boolean {
        if (client.isConnected) return true
        try {
            client.connect(MqttConnectOptions().apply {
                userName = user
                password = this@Broker.password.toCharArray()
                isAutomaticReconnect = true
                maxInflight = 500
                setWill(HomeAssistant.STATUS, "offline".toByteArray(), 1, true)
            }).waitForCompletion(15_000)
        } catch (e: MqttException) {
            if (e.reasonCode != MqttException.REASON_CODE_CONNECT_IN_PROGRESS.toInt()) log("Can't reach the MQTT broker: ${e.message}")
        }
        return client.isConnected
    }

    fun retain(topic: String, text: String) {
        if (sent[topic] == text) return
        if (publish(topic, text, true)) sent[topic] = text
    }

    fun say(text: String) {
        log("Announcing: $text")
        publish(HomeAssistant.ANNOUNCE, text, false)
    }

    private fun publish(topic: String, text: String, retained: Boolean): Boolean = try {
        client.publish(topic, text.toByteArray(), 1, retained)
        true
    } catch (e: MqttException) {
        log("Couldn't publish: ${e.message}")
        false
    }

    fun close() {
        runCatching { client.publish(HomeAssistant.STATUS, "offline".toByteArray(), 1, true).waitForCompletion(2_000) }
        runCatching { client.disconnect().waitForCompletion(2_000) }
        runCatching { client.close() }
    }
}

fun log(text: String) = println(text)
